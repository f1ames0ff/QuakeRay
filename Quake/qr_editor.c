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

// qr_editor.c -- qr light editor: realtime material editor for the qray renderer.
//
// Console commands: qr_editor (which opens the mode chooser) / qr_editor_stop.
//
// While the editor runs the view belongs to a free camera (the player stands
// still): aim with the crosshair, fire selects the face under it and opens the
// material panel on the right edge of the screen. The panel is Dear ImGui
// (Quake/qr_gui.cpp), and it edits the qray.materials.yaml parameters of every
// animation frame of the picked texture (medkits, blinking buttons, ...).
// The world is frozen while the editor runs (the server is paused and cl.time
// stands still, so nothing animates). Apply writes the session to
// qray.materials.editor.yaml; Exit asks whether to save, and only Save copies
// the session file over <gamedir>/qray.materials.yaml (backing the previous
// file up as qray.backup_materials.yaml) — a mod's qray.materials.yaml overrides
// the id1 one, both because it is loaded after it and because Save writes to the
// mod's file.
//
// Editing model: the editor mutates the live rt_material_t structs and
// re-synthesizes the affected textures (TexMgr_ReloadImagesForMaterial). That
// replaces the material's QrMaterial, and the traced world bakes a material's
// texture indices when it is uploaded, so after a batch of edits the world is
// asked to re-upload itself — the rt_require_static_submit mechanism the light
// style cvar already uses — which also re-collects its emissive lights. A full
// snapshot of both material lists is taken on start (and re-taken after Apply)
// so Cancel/Exit can restore the yaml state.
//
// The light editor shares the camera and the session
// flow and keeps its emitter overrides and the level's custom dlights and fog
// in one file, <gamedir>/qray.lights.yaml, with its own session and backup.

#include "quakedef.h"
#include "glquake.h"
#include "gl_model.h"
#include "gl_texmgr.h"
#include "gl_heap.h"
#include "rt_material.h"
#include "rt_lights.h"
#include "rt_light_volume_local.h"
#include "rt_dtal_debug.h"
#include "rt_pkz.h"
#include "keys.h"
#include "client.h"
#include "server.h"
#include "world.h"
#include "console.h"
#include "mathlib.h"
#include "input.h"
#include "cursor.h"
#include "vid.h"
#include "atomics.h"

#include "SDL.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "qr_editor.h"
#include "qr_gui.h"
#include "snd_eq.h"
#include "photocam.h"
#include "observer.h"

#include <ctype.h>
#ifndef _WIN32
#include <dirent.h>
#endif
#include <errno.h>
#include <math.h>
#include <stdarg.h>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4505)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_BMP
#define STBI_NO_PSD
#define STBI_NO_GIF
#define STBI_NO_HDR
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_LINEAR
#define STBI_NO_STDIO
#define STBI_MALLOC(sz)        Mem_Alloc (sz)
#define STBI_REALLOC(p, newsz) Mem_Realloc (p, newsz)
#define STBI_FREE(p)           Mem_Free (p)
#include "stb_image.h"

#ifdef _MSC_VER
#pragma warning(pop)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

extern vec3_t     vpn, vright, vup, r_origin; // gl_rmain.c
extern float      r_fovy;                     // gl_rmain.c
extern qboolean   keydown[MAX_KEYS];          // keys.c
extern kbutton_t  in_forward, in_back, in_moveleft, in_moveright, in_up, in_down, in_jump; // cl_input.c
extern atomic_uint32_t rt_require_static_submit; // gl_rmain.c
extern atomic_uint32_t rt_require_world_light_recollect; // gl_rmain.c
extern qboolean        texmgr_live_material_replaced; // gl_texmgr.c
// The editor edits what the new light system builds (TAL and the fake dlights
// of materials); the old system has neither, so it refuses to start on it.
extern cvar_t rt_truelight; // gl_vidsdl.c
extern cvar_t rt_dtal_debug; // gl_vidsdl.c: draw the DTAL of models and sprites
extern cvar_t rt_dtal_clearance, rt_dtal_maxpolys, rt_dtal_minarea, rt_dtal_groups, rt_dtal_spacing;
extern cvar_t rt_dtal_proxy;
extern cvar_t rt_dtal_proxy_minarea;
extern cvar_t rt_dtal_proxy_model_minarea;
extern cvar_t rt_dtal_maxgroups;
extern cvar_t rt_level_light_maxpolys;
extern cvar_t rt_dtal_model_budget, rt_dtal_model_maxpolys, rt_dtal_model_minarea;
extern cvar_t rt_water_speed, rt_water_normstren, rt_water_normsharp, rt_water_scale;

// The level's own fog (gl_fog.c): read through the getters and written through
// the `fog` command, the same path a map's key and the console use; a density of
// 0 draws no fog.
float Fog_GetDensity (void);
void  Fog_GetColor (float *c);
qboolean Fog_Enabled (void);
extern cvar_t rt_dlight_radius, rt_dlight_intensity; // gl_vidsdl.c
extern cvar_t rt_light_shafts, rt_light_shafts_intensity, rt_light_shafts_resolution;

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------

enum
{
	QRE_T_FLOAT,
	QRE_T_INT,
	QRE_T_BOOL,
	QRE_T_TEXT,
	QRE_T_COLOR,
	QRE_T_COMBO,
};

enum
{
	PARAM_BASE,     // texture_base
	PARAM_NORMALS,  // texture_normals
	PARAM_HEIGHT,   // texture_height
	PARAM_EMISSIVE, // texture_emissive
	PARAM_OVERLAY,  // texture_overlay
	PARAM_GLOSS,    // texture_gloss
	PARAM_SSS_TEX,  // texture_sss
	PARAM_TSCALE_U, // texture_scale_u
	PARAM_TSCALE_V, // texture_scale_v
	PARAM_TOFFS_U,  // texture_offset_u
	PARAM_TOFFS_V,  // texture_offset_v
	PARAM_BUMP,
	PARAM_PARALLAX,
	PARAM_ROUGH,
	PARAM_METAL,
	PARAM_BASEF,
	PARAM_METALALPHA,
	PARAM_MIRROR,
	PARAM_MATTYPE,
	PARAM_TRANSPARENCY,
	PARAM_GLASS_IOR,
	PARAM_GLASS_THICKNESS,
	PARAM_GLASS_COLOR,
	PARAM_SSS_STRENGTH,
	PARAM_SSS_RADIUS,
	PARAM_SSS_COLOR,
	PARAM_CSSS,
	PARAM_EXACTN,
	PARAM_FRAST,
	PARAM_ISLIGHT,
	PARAM_LSTYLES,
	PARAM_LCOLOR,
	PARAM_LBRIGHT,
	PARAM_EFOCUS,
	PARAM_ESOFT,
	PARAM_EPROJ,
	PARAM_LSHAFTS,
	PARAM_LSHAFTS_POWER,
	PARAM_LSHAFTS_DIST,
	PARAM_LSHAFTS_FALLOFF,
	PARAM_CEMIS,
	PARAM_EFACTOR,
	PARAM_EBLEND,
	PARAM_COUNT,
};

static const struct qre_param_s
{
	const char *section;
	const char *label;
	int         type;
	float       min, max, step;
	const char *tip;
} qre_params[PARAM_COUNT] = {
	[PARAM_BASE]     = { "Textures", "texture_base",     QRE_T_TEXT,  0, 0, 0,
	                     "The diffuse texture. NONE keeps the map's own; an authored file replaces it." },
	[PARAM_NORMALS]  = { NULL, "texture_normals",  QRE_T_TEXT,  0, 0, 0,
	                     "Per-pixel bump direction. Its alpha channel can drive metalness_from_normal_alpha." },
	[PARAM_HEIGHT]   = { NULL, "texture_height",   QRE_T_TEXT,  0, 0, 0,
	                     "Height map baked into normal alpha for Relief Parallax Occlusion Mapping (POM)." },
	[PARAM_EMISSIVE] = { NULL, "texture_emissive", QRE_T_TEXT,  0, 0, 0,
	                     "A luma mask image: what is bright in it is what the surface emits. Replaces luma." },
	[PARAM_OVERLAY]  = { NULL, "texture_overlay",  QRE_T_TEXT,  0, 0, 0,
	                     "RGBA paint: alpha sets coverage and RGB sets colour. On traced glass a separate matte layer uses the sun, up to 16 cluster lights with visibility tests and environment ambient, then blends continuously over the glass. It does not use the lighting of the background seen through the pane. No random coverage switching; base cutouts remain unchanged. rt_no_textures 1 shows unlit overlay coverage for diagnosis." },
	[PARAM_GLOSS]    = { NULL, "texture_gloss",    QRE_T_TEXT,  0, 0, 0,
	                     "White means mirror-smooth, black means rough (roughness = 1 - gloss). Ignored while roughness_override is set." },
	[PARAM_SSS_TEX]  = { NULL, "texture_sss",      QRE_T_TEXT,  0, 0, 0,
	                     "Greyscale/luminance subsurface scattering mask texture (combined with sss blocks)." },
	[PARAM_TSCALE_U] = { NULL, "texture_scale_u",  QRE_T_FLOAT, 0.05f, 16, 0.01f,
	                     "Horizontal texture repeat: 1 keeps the map's own mapping, 2 repeats every texture_* map twice across it. Applies to every texture_* key at once." },
	[PARAM_TSCALE_V] = { NULL, "texture_scale_v",  QRE_T_FLOAT, 0.05f, 16, 0.01f,
	                     "Vertical texture repeat, the pair of texture_scale_u. Applies to every texture_* key at once." },
	[PARAM_TOFFS_U]  = { NULL, "texture_offset_u", QRE_T_FLOAT, -8, 8, 0.01f,
	                     "Horizontal shift of every texture_* map, in texture repeats: moves the mapping without changing its scale." },
	[PARAM_TOFFS_V]  = { NULL, "texture_offset_v", QRE_T_FLOAT, -8, 8, 0.01f,
	                     "Vertical shift of every texture_* map, the pair of texture_offset_u." },
	[PARAM_BUMP]     = { "Surface", "bump_scale",       QRE_T_FLOAT, 0, 4, 0.01f,
	                     "How pronounced the normal map's bumps are. Needs texture_normals." },
	[PARAM_PARALLAX] = { NULL, "parallax_scale",   QRE_T_FLOAT, 0, 0.15f, 0.005f,
	                     "Relief POM depth scale (0 = off). Needs texture_normals and texture_height." },
	[PARAM_ROUGH]    = { NULL, "roughness_override", QRE_T_FLOAT, 0, 1, 0.01f,
	                     "Ignore the gloss map and pin the roughness (0..1); 0 clears the override and hands the roughness back to the gloss map. Mirror forces 0; glass keeps its override." },
	[PARAM_METAL]    = { NULL, "metalness_factor", QRE_T_FLOAT, 0, 1, 0.01f,
	                     "How metal-like the surface is. With metalness_from_normal_alpha it scales that mask." },
	[PARAM_BASEF]    = { NULL, "base_factor",      QRE_T_FLOAT, 0, 4, 0.01f,
	                     "Multiplies the albedo: dims or lifts the whole texture." },
	[PARAM_METALALPHA] = { NULL, "metalness_from_normal_alpha", QRE_T_BOOL, 0, 0, 0,
	                     "Read metalness from the normal map's alpha channel instead of a flat factor." },
	[PARAM_MIRROR]   = { NULL, "mirror",           QRE_T_BOOL,  0, 0, 0,
	                     "Mirror-smooth reflection; roughness is forced to 0 unless glass or water takes precedence." },
	[PARAM_MATTYPE]  = { NULL, "material",         QRE_T_COMBO, 0, 0, 0,
	                     "The pass-through the surface takes: none keeps it solid, glass turns it into a refracting pane (the glass rows below set how it bends and tints), water turns it into a liquid volume that refracts and absorbs like the map's water (its look is the Water / Acid section of the System tab). Glass and water win over mirror." },
	[PARAM_TRANSPARENCY] = { NULL, "transparency", QRE_T_FLOAT, 0, 1, 0.01f,
	                     "How much light the glass passes and how much its texture absorbs: 1 passes the image with the glass colour alone (the texture blocks nothing), lower values dim it and absorb it per channel towards the diffuse texture, and 0 blocks the transmission entirely so only the reflection remains. Needs material_glass." },
	[PARAM_GLASS_IOR] = { NULL, "glass_ior",       QRE_T_FLOAT, 0, 5, 0.01f,
	                     "The pane's index of refraction (1..5): what it bends, how strong the mirror reflection at grazing angles is. 0 uses the engine's rt_refr_glass. Needs material_glass." },
	[PARAM_GLASS_THICKNESS] = { NULL, "glass_thickness", QRE_T_FLOAT, 0, 64, 0.1f,
	                     "How thick the pane is, in world units: the view through it is shifted by where the ray leaves the far face, and the light through it lands shifted the same way. The shift shows at a slant; straight through the pane and against the sky it is zero. 0 is an infinitely thin pane that only tints and reflects. Needs material_glass." },
	[PARAM_GLASS_COLOR] = { NULL, "glass_color", QRE_T_COLOR, 0, 0, 0,
	                     "The colour of the glass, multiplied into the transmitted view and the light that crosses the pane. White leaves what passes uncoloured. Needs material_glass." },
	[PARAM_SSS_STRENGTH] = { "Subsurface", "sss_strength", QRE_T_FLOAT, 0, 1, 0.01f,
	                     "Global subsurface scattering diffusion and back-lit translucency strength (0..1)." },
	[PARAM_SSS_RADIUS] = { NULL, "sss_radius", QRE_T_FLOAT, 0, 1, 0.001f,
	                     "Mean free path scatter radius in meters (0..1). Disabled for glass, water and mirrors." },
	[PARAM_SSS_COLOR] = { NULL, "sss_color", QRE_T_COLOR, 0, 0, 0,
	                     "Subsurface scatter tint (RGB) for Burley diffusion and transmitted back-lighting." },
	[PARAM_CSSS]     = { NULL, "sss",        QRE_T_BOOL,  0, 0, 0,
	                     "Select subsurface areas by eyedropper colour or UV polygon (up to ten blocks)." },
	[PARAM_EXACTN]   = { "Model", "exact_normals",    QRE_T_BOOL,  0, 0, 0,
	                     "Use the model's own vertex normals instead of generated ones (models only)." },
	[PARAM_FRAST]    = { NULL, "force_rasterize",  QRE_T_BOOL,  0, 0, 0,
	                     "Draw the model or sprite with the rasterizer instead of tracing it (models only)." },
	[PARAM_ISLIGHT]  = { "Light", "is_light",     QRE_T_BOOL,  0, 0, 0,
	                     "The surface casts light into the scene, not only glows." },
	[PARAM_LSTYLES]  = { NULL, "light_styles",   QRE_T_BOOL,  0, 0, 0,
	                     "Tick to let the map's light styles dim this light; off by default, so a light stays at full brightness unless it asks otherwise." },
	[PARAM_LCOLOR]   = { NULL, "light_color",      QRE_T_COLOR, 0, 0, 0,
	                     "The color of the light the surface casts; needs is_light." },
	[PARAM_LBRIGHT]  = { NULL, "light_brightness", QRE_T_FLOAT, 0.001f, 1000, 0.0001f,
	                     "How bright the light the surface casts is; the visible glow is set by emissive_factor and does not change with this." },
	[PARAM_EFACTOR]  = { "Luma", "emissive_factor", QRE_T_FLOAT, 0, 5, 0.01f,
	                     "Scales the texture_emissive mask's emission: below 1 it dims, above 1 it brightens." },
	[PARAM_EBLEND]   = { NULL, "luma_blend", QRE_T_COMBO, 0, 0, 0,
	                     "How the texture_emissive mask's glow is composited into the frame; cvar follows rt_emis_blend." },
	[PARAM_EFOCUS]   = { "Light", "light_focus",   QRE_T_FLOAT, 0, 90, 0.01f,
	                     "Makes the light the surface casts a beam: its half-angle around the normal, in degrees. Full brightness up to it, nothing beyond. The edge is softened inward from this angle by light_focus_soft. 0 authors no cone (a projector then uses its 45-degree default), which is what an unauthored light_focus means." },
	[PARAM_ESOFT]    = { NULL, "light_focus_soft", QRE_T_FLOAT, 0, 90, 0.01f,
	                     "How wide the beam's soft edge is, in absolute degrees: brightness holds to (light_focus - light_focus_soft) and then falls smoothly (smoothstep squared) to zero at the focus angle, so the edge always grows inward from it. In a projector it blurs the projected pattern too. An unauthored value shows the engine's own default: 45 degrees under a projector, a tenth of the focus angle otherwise; 0 is a nearly hard edge." },
	[PARAM_EPROJ]    = { NULL, "light_projector", QRE_T_BOOL, 0, 0, 0,
	                     "Gobo: the light reads its emissive mask along the direction of each point it lights instead of at a point on the surface, so the pattern is projected across the beam instead of washing out. The mask is read over the same cone (light_focus; no key = 45 degrees) and light_focus_soft blurs the projected pattern too, reading it from a blurrier mip as the edge grows." },
	[PARAM_LSHAFTS]  = { NULL, "light_shafts",   QRE_T_BOOL, 0, 0, 0,
	                     "Draw volumetric light shafts from this surface, so the light it casts is visible in the air. The shafts follow the light's colour, its whole area and its cone; a light without them stays invisible in the air, while the surfaces it lights do not change." },
	[PARAM_LSHAFTS_POWER] = { NULL, "light_shafts_power", QRE_T_FLOAT, 0, 16, 0.01f,
	                     "Opacity and brightness of this light type's volumetric shafts without shrinking their distance (0 turns them off). Applies only while light_shafts is on; does not change surface lighting." },
	[PARAM_LSHAFTS_DIST] = { NULL, "light_shafts_distance", QRE_T_FLOAT, 0, 25, 0.1f,
	                     "How far the volumetric shafts reach in meters (0.5..25). Set 0 to use the light's automatic distance." },
	[PARAM_LSHAFTS_FALLOFF] = { NULL, "light_shafts_falloff", QRE_T_FLOAT, 0, 4, 0.05f,
	                     "How quickly the shafts fade with distance (0 = nearly steady until the end fade, 1 = smooth default fade, higher = stronger near the lamp and faster decay)." },
	[PARAM_CEMIS]    = { "Luma", "luma",   QRE_T_BOOL,  0, 0, 0,
	                     "Glow by color: every block below matches its own color and carries its own threshold, feather, emissive_factor and blend." },
};

// The emissive blend modes as the combos offer them: the index is the mode's
// value plus one, so index 0 is "cvar" (-1) and the rest line up with
// RT_MAT_EmissiveBlendName.
static const char *const qre_emissive_blends[] = {
	"cvar", "off", "normal", "screen", "overlay", "hard light", "color dodge"
};

static const char *const qre_mat_types[] = {
	"none", "glass", "water"
};

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

#define QRE_GROUP_MAX    32
#define QRE_ENTITY_MAX   64
#define QRE_ANIM_MAX     8
#define QRE_DIRTY_MAX    64
#define QRE_TOUCHED_MAX  512
#define QRE_PREVIEW_SLOTS QRE_GROUP_MAX

// One texture preview: the QrMaterial the panel draws and the pixels the color
// picker samples, cached under the key of what they were built from, one slot
// per group entry so rebuilding one section never frees a material another
// section's draw command already names.
typedef struct
{
	const char *name;
	int         first;
	int         last;
} qre_anim_t;

typedef struct qre_preview_s
{
	char        key[MAX_QPATH * 2 + 32];
	QrMaterial  mat;
	byte       *pixels;
	int         w, h;
	unsigned    last_frame;
} qre_preview_t;

// What the editor edits: the surfaces (qray.materials.yaml) or the dynamic
// lights the emitters cast (qray.lights.yaml). The camera, the picking and the flow
// (Apply / Cancel / the exit dialog) are shared; the panel and the files differ.
enum
{
	QRE_MODE_MATERIAL = 0,
	QRE_MODE_LIGHT    = 1,
};

static struct
{
	qboolean active;
	qboolean panel_open;
	qboolean torch;

	vec3_t cam_origin;
	vec3_t player_viewangles;

	// the picked / hovered face (hover is updated while flying); ent is NULL
	// for a world face and the brush entity for a model face. A model/sprite
	// pick has no surface: pick_glt is its skin texture and pick_surf is NULL.
	qmodel_t    *pick_model;
	msurface_t  *pick_surf;
	entity_t    *pick_ent;
	gltexture_t *pick_glt;
	qmodel_t    *hover_model;
	msurface_t  *hover_surf;
	entity_t    *hover_ent;
	gltexture_t *hover_glt;

	// the picked texture's normalized material name (what the panel shows and
	// the group was built from; the engine name carries a maps/<map>.bsp: prefix)
	char         pick_name[MAX_QPATH];

	// the material group (animation frames) shown by the panel
	rt_material_t *group[QRE_GROUP_MAX];
	int            group_count;
	// detached defaults for the animation frames a model pick shows before any
	// of them has a yaml entry (each becomes a material on its first change)
	rt_material_t  extra[QRE_GROUP_MAX];
	int            extra_count;

	// the frame blocks of a model or sprite pick: the settings one frame hands
	// to another (Copy/Paste), the frame the panel shows and edits, and the
	// entity value the frame override has to give back
	rt_material_t mat_clip;
	qboolean      mat_clip_valid;
	int           frame_tex;
	entity_t     *frame_backup_ent;
	int           frame_backup_value;
	qboolean      frame_backup_is_sprite;
	qboolean      frame_backup_is_brush;
	qboolean      frame_backup_valid;

	// snapshot of both material lists: applied checkpoint (Cancel / per-param
	// Reset) and disk baseline (Exit -> No / Discard, taken once on mode start)
	rt_material_t *snap_global;
	int            snap_global_count;
	rt_material_t *snap_map;
	int            snap_map_count;
	rt_material_t *snap_disk_global;
	int            snap_disk_global_count;
	rt_material_t *snap_disk_map;
	int            snap_disk_map_count;

	// snapshot of the light overrides, and the light names the session touched
	rt_light_t *snap_lights;
	int         snap_light_count;
	rt_light_t *snap_disk_lights;
	int         snap_disk_light_count;
	char        light_touched[QRE_TOUCHED_MAX][RT_LIGHT_NAME_MAX];
	int         light_touched_count;
	int         applied_light_touched_count;

	// snapshot of the custom lights and the fog that was in effect (its color,
	// density and enabled flag): the Custom tab and the Global tab edit the
	// live state without marking anything, so the applied checkpoint drives
	// Cancel/Reset/QRE_CustomTouched while the disk baseline drives Discard.
	rt_custom_light_t snap_custom[RT_CUSTOM_LIGHTS_MAX];
	int               snap_custom_count;
	// live index -> snapshot index, -1 for a light added in this session: a
	// removal shifts the live list, and the per-field reset must follow
	int               snap_custom_map[RT_CUSTOM_LIGHTS_MAX];
	float             snap_fog_color[3];
	float             snap_fog_density;
	qboolean          snap_fog_enabled;
	rt_custom_light_t snap_disk_custom[RT_CUSTOM_LIGHTS_MAX];
	int               snap_disk_custom_count;
	float             snap_disk_fog_color[3];
	float             snap_disk_fog_density;
	qboolean          snap_disk_fog_enabled;

	// the light editor: the light the crosshair is over, and the one selected
	// (the panel edits the entry of the selected light's emitter)
	rt_tracked_light_t sel_light;
	qboolean           sel_light_valid;
	int                hover_light;

	// the light editor's tabs: 0 = the selected emitter, 1 = the sky, clouds
	// and sun (the global settings)
	int light_tab;
	int luma_sel[QRE_GROUP_MAX];
	rt_emissive_t luma_clip;
	qboolean      luma_clip_valid;
	int           sss_sel[QRE_GROUP_MAX];
	rt_sss_block_t sss_clip;
	qboolean      sss_clip_valid;

	// the Global tab's "Global settings": on, the sky, sun and cloud settings
	// belong to the config (all levels); off, they are saved for this level
	qboolean sky_global;

	int mat_tab;

	qmodel_t  *entity_weapons[QRE_ENTITY_MAX];
	int        entity_weapon_count;
	qboolean   entity_list_built;
	qmodel_t  *entity_sel_model;
	qmodel_t  *entity_preview_model;
	qre_anim_t entity_anims[QRE_ANIM_MAX];
	int        entity_anim_count;
	int        entity_anim;
	int        entity_frame;

	// the Custom tab's placement mode: "Add light" waits for the fire button and
	// drops the new light where the crosshair hits
	qboolean custom_placing;

	qboolean          custom_cloning;
	rt_custom_light_t clone_source;

	qboolean panel_drawing;
	qboolean stop_pending;
	qboolean stop_pending_restore;
	vec3_t   pick_impact;       // the last pick's hit point (QRE_TracePick)

	// the axis gizmo drag of the selected custom light
	qboolean custom_dragging;
	qboolean custom_drag_dir;
	int      custom_drag_axis;
	int      custom_drag_index;
	vec3_t   custom_drag_origin;
	vec3_t   custom_drag_dir_start;
	vec3_t   custom_drag_vector;
	float    custom_drag_mouse[2];

	// the flying-mode drag of the light under the crosshair (Alt+LMB grabs,
	// LMB drops, Esc returns it)
	qboolean    light_dragging;
	int         light_drag_kind;
	int         light_drag_custom;
	char        light_drag_name[RT_LIGHT_NAME_MAX];
	char        light_drag_key[RT_LIGHT_NAME_MAX];
	rt_light_t *light_drag_entry;
	qboolean    light_drag_created;
	qboolean    light_drag_backup_valid;
	rt_light_t  light_drag_backup;
	vec3_t      light_drag_emitter;
	vec3_t      light_drag_custom_origin;

	qboolean gizmo_fly_drag;
	float    gizmo_fly_mouse[2];
	float    gizmo_fly_dir[2];      // the axis' screen direction, frozen at the press
	float    gizmo_fly_len;         // its pixel length, frozen at the press too
	qboolean gizmo_fly_basis;       // whether the press could measure the axis
	vec3_t   gizmo_fly_anchor_local;

	// which of the two editors this is
	int mode;
	qboolean choosing;

	// the session files, resolved on start: <gamedir>/qray.materials.yaml (or
	// qray.lights.yaml) is the file the editor saves to (a mod's file overrides
	// the id1 one), the .editor.yaml file carries the session until the exit
	// dialog decides and the backup keeps the target as it was before a save
	char target_file[MAX_OSPATH];
	char editor_file[MAX_OSPATH];
	char backup_file[MAX_OSPATH];

	// a material created by the editor for a texture that has none in yaml
	rt_material_t tmp_mat;
	qboolean      tmp_appended;

	// the exit dialog is up: Save/Discard, the editor keeps running until
	// answered; prompt_from_flying is the mode to go back to when dismissed
	qboolean exit_prompt;
	qboolean reset_prompt;
	qboolean reset_pending;
	qboolean regen_prompt;
	qboolean regen_pending;
	qboolean force_write;
	qboolean has_applied;
	qboolean applied_wrote_config;
	qboolean prompt_from_flying;

	// the pause state the editor found, restored when it closes
	qboolean sv_paused_prev;
	qboolean pause_world;

	// the base-texture previews of the selected material (the emissive color
	// picker): one slot per group entry in flight, so a section rebuild never
	// destroys a material an earlier section's draw command still names
	qre_preview_t preview[QRE_PREVIEW_SLOTS];

	// materials waiting for live re-synthesis / all touched this session
	char    dirty[QRE_DIRTY_MAX][MAX_QPATH];
	qboolean dirty_full[QRE_DIRTY_MAX];
	qboolean dirty_light[QRE_DIRTY_MAX];
	int     dirty_count;
	char    touched[QRE_TOUCHED_MAX][MAX_QPATH];
	int     touched_count;
	int     applied_touched_count;

	char    texture_error_text[MAX_OSPATH];
	char    texture_error_reason[64];
	int     texture_error_group;
	int     texture_error_param;

	qboolean texture_browser_open;
	int      texture_browser_group;
	int      texture_browser_param;
} qre;

// The panel keeps one form instance per tab: the Materials tab and the Entities tab each hold
// the material or model they opened, so switching tabs shows both without losing either.
typedef struct
{
	qmodel_t      *pick_model;
	msurface_t    *pick_surf;
	entity_t      *pick_ent;
	gltexture_t   *pick_glt;
	char           pick_name[MAX_QPATH];
	rt_material_t *group[QRE_GROUP_MAX];
	int            group_kind[QRE_GROUP_MAX]; // >=0 an extra index, -1 a live material, -2 tmp_mat
	char           group_name[QRE_GROUP_MAX][MAX_QPATH];
	int            group_count;
	rt_material_t  extra[QRE_GROUP_MAX];
	int            extra_count;
	rt_material_t  tmp_mat;
	qboolean       tmp_appended;
	int            frame_tex;
	int            luma_sel[QRE_GROUP_MAX];
	int            sss_sel[QRE_GROUP_MAX];
	qmodel_t      *entity_sel_model;
	qmodel_t      *entity_preview_model;
	qre_anim_t     entity_anims[QRE_ANIM_MAX];
	int            entity_anim_count;
	int            entity_anim;
	int            entity_frame;
} qre_instance_t;

static qre_instance_t qre_instances[2];
static int            qre_instance_cur;

static void QRE_InstanceSave (qre_instance_t *dst)
{
	int i;

	dst->pick_model = qre.pick_model;
	dst->pick_surf = qre.pick_surf;
	dst->pick_ent = qre.pick_ent;
	dst->pick_glt = qre.pick_glt;
	q_strlcpy (dst->pick_name, qre.pick_name, sizeof (dst->pick_name));
	dst->frame_tex = qre.frame_tex;
	memcpy (dst->luma_sel, qre.luma_sel, sizeof (dst->luma_sel));
	for (i = 0; i < QRE_GROUP_MAX; i++)
		dst->sss_sel[i] = qre.sss_sel[i];
	dst->entity_sel_model = qre.entity_sel_model;
	dst->entity_preview_model = qre.entity_preview_model;
	memcpy (dst->entity_anims, qre.entity_anims, sizeof (dst->entity_anims));
	dst->entity_anim_count = qre.entity_anim_count;
	dst->entity_anim = qre.entity_anim;
	dst->entity_frame = qre.entity_frame;
	dst->group_count = qre.group_count;
	dst->extra_count = qre.extra_count;
	memcpy (dst->extra, qre.extra, sizeof (dst->extra));
	dst->tmp_mat = qre.tmp_mat;
	dst->tmp_appended = qre.tmp_appended;

	for (i = 0; i < qre.group_count; i++)
	{
		rt_material_t *m = qre.group[i];

		if (m == &qre.tmp_mat)
		{
			dst->group[i] = NULL;
			dst->group_kind[i] = -2;
		}
		else if ((uintptr_t) m >= (uintptr_t) &qre.extra[0] &&
		         (uintptr_t) m < (uintptr_t) &qre.extra[QRE_GROUP_MAX])
		{
			dst->group[i] = NULL;
			dst->group_kind[i] = (int) (m - &qre.extra[0]);
		}
		else
		{
			dst->group[i] = m;
			dst->group_kind[i] = -1;
			q_strlcpy (dst->group_name[i], m->name, sizeof (dst->group_name[i]));
		}
	}
}

static void QRE_ResolveGroup (const char *texname);

static void QRE_InstanceLoad (const qre_instance_t *src)
{
	qboolean resolve = false;
	int      i;

	qre.pick_model = src->pick_model;
	qre.pick_surf = src->pick_surf;
	qre.pick_ent = src->pick_ent;
	qre.pick_glt = src->pick_glt;
	q_strlcpy (qre.pick_name, src->pick_name, sizeof (qre.pick_name));
	qre.frame_tex = src->frame_tex;
	memcpy (qre.luma_sel, src->luma_sel, sizeof (qre.luma_sel));
	for (i = 0; i < QRE_GROUP_MAX; i++)
		qre.sss_sel[i] = src->sss_sel[i];
	qre.entity_sel_model = src->entity_sel_model;
	qre.entity_preview_model = src->entity_preview_model;
	memcpy (qre.entity_anims, src->entity_anims, sizeof (qre.entity_anims));
	qre.entity_anim_count = src->entity_anim_count;
	qre.entity_anim = src->entity_anim;
	qre.entity_frame = src->entity_frame;
	qre.group_count = src->group_count;
	qre.extra_count = src->extra_count;
	memcpy (qre.extra, src->extra, sizeof (qre.extra));
	qre.tmp_mat = src->tmp_mat;
	qre.tmp_appended = src->tmp_appended;

	for (i = 0; i < src->group_count; i++)
	{
		if (src->group_kind[i] == -2)
		{
			qre.group[i] = &qre.tmp_mat;
			if (RT_MAT_Find (qre.group[i]->name) != NULL)
				resolve = true;
		}
		else if (src->group_kind[i] == -1)
		{
			qre.group[i] = src->group[i];

			if (qre.group[i] == NULL || !qre.group[i]->valid ||
			    strcmp (qre.group[i]->name, src->group_name[i]) != 0)
				resolve = true;
		}
		else
		{
			qre.group[i] = &qre.extra[src->group_kind[i]];
			if (RT_MAT_Find (qre.group[i]->name) != NULL)
				resolve = true;
		}
	}

	if (resolve)
	{
		if (qre.pick_name[0])
			QRE_ResolveGroup (qre.pick_name);
		else
			qre.group_count = 0;
	}
}

static void QRE_TextureErrorClear (void);

static void QRE_InstanceSwitch (int inst)
{
	if (qre_instance_cur >= 0)
		QRE_InstanceSave (&qre_instances[qre_instance_cur]);

	QRE_TextureErrorClear ();
	QRE_InstanceLoad (&qre_instances[inst]);
	qre_instance_cur = inst;
}

// forward declarations (the panel code sits above the apply/save code)
static void     QRE_Apply (void);
static void     QRE_Cancel (void);
static void     QRE_StopEditor (qboolean restore);
static void     QRE_ClosePanel (void);
static void     QRE_RequestExit (void);
static void     QRE_StartMode (int mode);
static void     QRE_BackToChooser (void);
static void     QRE_ResetAll (void);
static void     QRE_RegenerateLights (void);
static void     QRE_GlobalsRestore (qboolean to_disk);
static qboolean QRE_GlobalsTouched (void);
enum
{
	QRE_WRITE_EMPTY = 0, // nothing left to persist (valid no-op; stale editor_file removed)
	QRE_WRITE_WROTE = 1, // session file written cleanly
	QRE_WRITE_ERROR = -1 // real filesystem / I/O failure
};

static qboolean QRE_SkyGlobalTouched (void);
static int      QRE_WriteSession (void);
static qboolean QRE_FileExists (const char *path);
static void     QRE_SessionSave (void);
static void     QRE_SessionDiscard (void);
static void     QRE_ClearSessionState (void);
static void     QRE_CancelLightDrag (void);
static void     QRE_UpdateLightDrag (void);
static void     QRE_CustomGizmoCancel (void);
static void     QRE_HostSetFogEnabled (qboolean enabled);
static void     QRE_HostSetFog (float density, float r, float g, float b);
static void     QRE_ClearSunPlacement (void);
static void     QRE_ResetActions (void);
static void     QRE_PreviewPump (void);
static void     QRE_QueueTexture (int g, int p, const char *value);
static void     QRE_OpenTextureBrowser (int g, int p);
static qboolean QRE_TextureBrowserHasName (const char *name);
static byte *QRE_TextureBrowserResolve (const char *name, int *width, int *height);
static void QRE_TextureBrowserPumpBuild (void);
static void QRE_TexturePreviewPump (void);

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

// "textures/+3_med25" -> 3, "progs/flame.mdl:frame2" -> 2 (a model or sprite
// skin frame); the ring base and the digit live in rt_material.c, shared with
// the renderer-side group enumeration.
static int QRE_FrameDigit (const char *name)
{
	return RT_MAT_FrameDigit (name);
}

static void QRE_GroupBaseOf (const char *name, char *out, size_t outsize)
{
	RT_MAT_GroupBaseOf (name, out, outsize);
}

static void QRE_MaterialName (const char *texname, char *out, size_t outsize)
{
	char *dot;

	RT_MAT_NormalizeName (texname, out, outsize);
	dot = strrchr (out, '.');
	if (dot && !strchr (dot, ':'))
		*dot = '\0';
}

static qboolean QRE_NameInGroup (const char *matname, const char *groupbase)
{
	char base[MAX_QPATH];

	QRE_GroupBaseOf (matname, base, sizeof (base));
	return !strcmp (base, groupbase);
}

// Editor feedback goes to the ImGui notification line and to the console log.
static void QRE_Notify (const char *fmt, ...) FUNC_PRINTF (1, 2);

static void QRE_Notify (const char *fmt, ...)
{
	char    buf[256];
	va_list ap;

	va_start (ap, fmt);
	vsnprintf (buf, sizeof (buf), fmt, ap);
	va_end (ap);

	QR_GUI_Notify (buf);
	Con_Printf ("qr editor: %s\n", buf);
}

// The defaults of a material with no yaml entry: what the detached default is
// built from, and what a parameter of a material the editor created resets to.
static void QRE_InitDefault (rt_material_t *m, const char *name)
{
	memset (m, 0, sizeof (*m));
	m->valid = true;
	m->bump_scale = 1.0f;
	m->emissive_factor = 1.0f;
	m->emissive_blend = -1;
	m->emissive_focus = -1.0f;
	m->emissive_focus_soft = -1.0f;
	m->base_factor = 1.0f;
	m->transparency = 1.0f;
	m->glass_ior = 0.0f;
	m->glass_thickness = 2.0f;
	m->glass_color[0] = 1.0f;
	m->glass_color[1] = 1.0f;
	m->glass_color[2] = 1.0f;
	m->texture_scale_u = 1.0f;
	m->texture_scale_v = 1.0f;
	m->light_brightness = 1.0f;
	m->light_styles = false;
	m->color_emissive_threshold = 0.02f;
	RT_MAT_InitSubsurfaceDefaults (m);
	q_strlcpy (m->name, name, sizeof (m->name));
}

// ---------------------------------------------------------------------------
// Material snapshot (for Cancel/Exit)
// ---------------------------------------------------------------------------

static void QRE_TakeSnapshot (qboolean take_disk)
{
	int count;

	RT_MAT_GetList (RT_MAT_LIST_GLOBAL, &count);
	qre.snap_global_count = count;
	if (!qre.snap_global)
		qre.snap_global = (rt_material_t *)Mem_Alloc (RT_MAT_CAP_GLOBAL * sizeof (rt_material_t));
	memcpy (qre.snap_global, RT_MAT_GetList (RT_MAT_LIST_GLOBAL, NULL), (size_t)count * sizeof (rt_material_t));
	if (take_disk)
	{
		qre.snap_disk_global_count = count;
		if (!qre.snap_disk_global)
			qre.snap_disk_global = (rt_material_t *)Mem_Alloc (RT_MAT_CAP_GLOBAL * sizeof (rt_material_t));
		memcpy (qre.snap_disk_global, qre.snap_global, (size_t)count * sizeof (rt_material_t));
	}

	RT_MAT_GetList (RT_MAT_LIST_MAP, &count);
	qre.snap_map_count = count;
	if (!qre.snap_map)
		qre.snap_map = (rt_material_t *)Mem_Alloc (RT_MAT_CAP_MAP * sizeof (rt_material_t));
	memcpy (qre.snap_map, RT_MAT_GetList (RT_MAT_LIST_MAP, NULL), (size_t)count * sizeof (rt_material_t));
	if (take_disk)
	{
		qre.snap_disk_map_count = count;
		if (!qre.snap_disk_map)
			qre.snap_disk_map = (rt_material_t *)Mem_Alloc (RT_MAT_CAP_MAP * sizeof (rt_material_t));
		memcpy (qre.snap_disk_map, qre.snap_map, (size_t)count * sizeof (rt_material_t));
	}
}

static void QRE_RestoreSnapshot (qboolean to_disk)
{
	const rt_material_t *global_src = to_disk ? qre.snap_disk_global : qre.snap_global;
	const int            global_cnt = to_disk ? qre.snap_disk_global_count : qre.snap_global_count;
	const rt_material_t *map_src = to_disk ? qre.snap_disk_map : qre.snap_map;
	const int            map_cnt = to_disk ? qre.snap_disk_map_count : qre.snap_map_count;

	if (!global_src || !map_src)
		return;

	memcpy (RT_MAT_GetList (RT_MAT_LIST_GLOBAL, NULL), global_src, (size_t)global_cnt * sizeof (rt_material_t));
	memcpy (RT_MAT_GetList (RT_MAT_LIST_MAP, NULL), map_src, (size_t)map_cnt * sizeof (rt_material_t));

	// The lists may have grown since the snapshot (a material the editor
	// created); the lengths are part of what a snapshot restores.
	RT_MAT_SetListCounts (global_cnt, map_cnt);
}

static void QRE_FreeSnapshot (void)
{
	if (qre.snap_global)
		Mem_Free (qre.snap_global);
	if (qre.snap_map)
		Mem_Free (qre.snap_map);
	if (qre.snap_disk_global)
		Mem_Free (qre.snap_disk_global);
	if (qre.snap_disk_map)
		Mem_Free (qre.snap_disk_map);
	qre.snap_global = NULL;
	qre.snap_map = NULL;
	qre.snap_disk_global = NULL;
	qre.snap_disk_map = NULL;
	qre.snap_global_count = 0;
	qre.snap_map_count = 0;
	qre.snap_disk_global_count = 0;
	qre.snap_disk_map_count = 0;
}

// ---------------------------------------------------------------------------
// Light snapshot (for Cancel/Exit of the light editor)
// ---------------------------------------------------------------------------

// The custom lights and the fog the level came with: the Custom tab and the
// Global tab edit the live state in place (they do not mark anything), so the
// session's "touched" test compares against this snapshot and Cancel/Exit put
// it back.
static void QRE_TakeCustomSnapshot (qboolean take_disk)
{
	int                count = 0;
	rt_custom_light_t *lights = RT_CustomLights (&count);
	float              color[4];
	int                i;

	if (count > 0)
		memcpy (qre.snap_custom, lights, (size_t)count * sizeof (rt_custom_light_t));
	qre.snap_custom_count = count;

	for (i = 0; i < RT_CUSTOM_LIGHTS_MAX; i++)
		qre.snap_custom_map[i] = (i < count) ? i : -1;

	Fog_GetColor (color);
	qre.snap_fog_color[0] = color[0];
	qre.snap_fog_color[1] = color[1];
	qre.snap_fog_color[2] = color[2];
	qre.snap_fog_density = Fog_GetDensity ();
	qre.snap_fog_enabled = Fog_Enabled ();

	if (take_disk)
	{
		if (count > 0)
			memcpy (qre.snap_disk_custom, lights, (size_t)count * sizeof (rt_custom_light_t));
		qre.snap_disk_custom_count = count;
		VectorCopy (qre.snap_fog_color, qre.snap_disk_fog_color);
		qre.snap_disk_fog_density = qre.snap_fog_density;
		qre.snap_disk_fog_enabled = qre.snap_fog_enabled;
	}
}

#define QRE_FOG_EPS 1e-5f

static qboolean QRE_FogFloatDiffers (float a, float b)
{
	return (fabsf (a - b) > QRE_FOG_EPS) ? true : false;
}

static void QRE_RestoreCustomSnapshot (qboolean to_disk)
{
	rt_custom_light_t       *lights = RT_CustomLights (NULL);
	const rt_custom_light_t *src = to_disk ? qre.snap_disk_custom : qre.snap_custom;
	const int                src_count = to_disk ? qre.snap_disk_custom_count : qre.snap_custom_count;
	const float             *fog_color = to_disk ? qre.snap_disk_fog_color : qre.snap_fog_color;
	const float              fog_density = to_disk ? qre.snap_disk_fog_density : qre.snap_fog_density;
	const qboolean           fog_enabled = to_disk ? qre.snap_disk_fog_enabled : qre.snap_fog_enabled;
	float                    color[4];

	if (src_count > 0)
		memcpy (lights, src, (size_t)src_count * sizeof (rt_custom_light_t));
	RT_CustomLights_SetCount (src_count);

	// Invalidate selected custom light if the restored list is now shorter.
	if (qre.sel_light_valid && qre.sel_light.kind == RT_LIGHT_KIND_CUSTOM)
	{
		if (qre.sel_light.uniqueID <= (uint64_t)UINT32_MAX ||
		    (qre.sel_light.uniqueID - ((uint64_t)UINT32_MAX + 1)) >= (uint64_t)src_count)
		{
			QRE_CustomGizmoCancel ();
			qre.sel_light_valid = false;
			memset (&qre.sel_light, 0, sizeof (qre.sel_light));
		}
	}

	// the live list matches the snapshot again
	{
		int i;

		for (i = 0; i < RT_CUSTOM_LIGHTS_MAX; i++)
			qre.snap_custom_map[i] = (i < src_count) ? i : -1;
	}

	// the fog is engine state, not a cvar: apply directly via Fog_Update on the
	// main thread so Restore/Cancel/Exit never suffer 2-frame Cbuf lag or %f drift
	Fog_GetColor (color);
	if (QRE_FogFloatDiffers (color[0], fog_color[0]) ||
	    QRE_FogFloatDiffers (color[1], fog_color[1]) ||
	    QRE_FogFloatDiffers (color[2], fog_color[2]) ||
	    QRE_FogFloatDiffers (Fog_GetDensity (), fog_density))
	{
		QRE_HostSetFog (fog_density, fog_color[0], fog_color[1], fog_color[2]);
	}
	if (Fog_Enabled () != fog_enabled)
		QRE_HostSetFogEnabled (fog_enabled);
}

// Whether the live custom list or the fog differs from the snapshot: what the
// Custom tab's lights and the Global tab's fog contribute to the session.
static qboolean QRE_CustomTouched (void)
{
	int                count = 0;
	rt_custom_light_t *lights = RT_CustomLights (&count);
	float              color[4];

	if (count != qre.snap_custom_count)
		return true;
	if (count > 0 && memcmp (lights, qre.snap_custom, (size_t)count * sizeof (rt_custom_light_t)))
		return true;

	Fog_GetColor (color);
	if (QRE_FogFloatDiffers (color[0], qre.snap_fog_color[0]) ||
	    QRE_FogFloatDiffers (color[1], qre.snap_fog_color[1]) ||
	    QRE_FogFloatDiffers (color[2], qre.snap_fog_color[2]) ||
	    QRE_FogFloatDiffers (Fog_GetDensity (), qre.snap_fog_density) ||
	    Fog_Enabled () != qre.snap_fog_enabled)
		return true;

	return (qre.mode == QRE_MODE_LIGHT) ? RT_SkySettings_LevelDirty () : false;
}

// The light editor's session: the emitter overrides and the custom lights and
// fog, both kept in the gamedir's qray.lights.yaml.
static qboolean QRE_LightSessionTouched (void)
{
	return (qre.light_touched_count > 0 || QRE_CustomTouched () ||
	        QRE_GlobalsTouched () || QRE_SkyGlobalTouched ()) ? true : false;
}

static void QRE_TakeLightSnapshot (qboolean take_disk)
{
	rt_light_t *list = RT_LIGHT_List (&qre.snap_light_count);

	if (!qre.snap_lights)
		qre.snap_lights = (rt_light_t *)Mem_Alloc (RT_LIGHT_NAMES_MAX * sizeof (rt_light_t));
	memcpy (qre.snap_lights, list, (size_t)qre.snap_light_count * sizeof (rt_light_t));
	if (take_disk)
	{
		qre.snap_disk_light_count = qre.snap_light_count;
		if (!qre.snap_disk_lights)
			qre.snap_disk_lights = (rt_light_t *)Mem_Alloc (RT_LIGHT_NAMES_MAX * sizeof (rt_light_t));
		memcpy (qre.snap_disk_lights, qre.snap_lights, (size_t)qre.snap_disk_light_count * sizeof (rt_light_t));
	}

	QRE_TakeCustomSnapshot (take_disk);
}

static void QRE_RestoreLightSnapshot (qboolean to_disk)
{
	rt_light_t       *list = RT_LIGHT_List (NULL);
	const rt_light_t *src = to_disk ? qre.snap_disk_lights : qre.snap_lights;
	const int         src_count = to_disk ? qre.snap_disk_light_count : qre.snap_light_count;

	if (src)
	{
		memcpy (list, src, (size_t)src_count * sizeof (rt_light_t));
		RT_LIGHT_SetCount (src_count);
		Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
	}

	QRE_RestoreCustomSnapshot (to_disk);
	QRE_GlobalsRestore (to_disk);
}

static void QRE_FreeLightSnapshot (void)
{
	if (qre.snap_lights)
		Mem_Free (qre.snap_lights);
	if (qre.snap_disk_lights)
		Mem_Free (qre.snap_disk_lights);
	qre.snap_lights = NULL;
	qre.snap_disk_lights = NULL;
	qre.snap_light_count = 0;
	qre.snap_disk_light_count = 0;
	qre.snap_custom_count = 0;
	qre.snap_disk_custom_count = 0;
	qre.light_touched_count = 0;
	qre.applied_light_touched_count = 0;
}

// ---------------------------------------------------------------------------
// Dirty tracking and live re-synthesis
// ---------------------------------------------------------------------------

static qboolean QRE_NameInList (const char (*list)[MAX_QPATH], int count, const char *name)
{
	int i;

	for (i = 0; i < count; i++)
	{
		if (!strcmp (list[i], name))
			return true;
	}
	return false;
}

static qboolean QRE_LightNameInList (const char (*list)[RT_LIGHT_NAME_MAX], int count, const char *name)
{
	int i;

	for (i = 0; i < count; i++)
	{
		if (!strcmp (list[i], name))
			return true;
	}
	return false;
}

// The light names the session touched: what the session file writes besides the
// entries the target already carried.
static void QRE_TouchLight (const char *name)
{
	if (!name || !name[0])
		return;
	if (!QRE_LightNameInList (qre.light_touched, qre.light_touched_count, name) &&
	    qre.light_touched_count < QRE_TOUCHED_MAX)
		q_strlcpy (qre.light_touched[qre.light_touched_count++], name, RT_LIGHT_NAME_MAX);
}

static void QRE_MarkDirtyInternal (rt_material_t *m, qboolean full, qboolean light)
{
	static qboolean warned = false;
	int             i;

	if (!m || !m->name[0])
		return;

	if (!QRE_NameInList (qre.touched, qre.touched_count, m->name))
	{
		if (qre.touched_count < QRE_TOUCHED_MAX)
			q_strlcpy (qre.touched[qre.touched_count++], m->name, MAX_QPATH);
		else if (!warned)
		{
			warned = true;
			QRE_Notify ("too many materials edited at once; some will not be re-applied");
		}
	}

	for (i = 0; i < qre.dirty_count; i++)
	{
		if (!strcmp (qre.dirty[i], m->name))
		{
			if (full)
				qre.dirty_full[i] = true;
			if (light)
				qre.dirty_light[i] = true;
			return;
		}
	}

	if (qre.dirty_count < QRE_DIRTY_MAX)
	{
		q_strlcpy (qre.dirty[qre.dirty_count], m->name, MAX_QPATH);
		qre.dirty_full[qre.dirty_count] = full;
		qre.dirty_light[qre.dirty_count] = light;
		qre.dirty_count++;
	}
	else
	{
		warned = true;
		QRE_Notify ("too many materials edited at once; some will not be previewed");
	}
}

static void QRE_MarkDirty (rt_material_t *m)
{
	QRE_MarkDirtyInternal (m, false, false);
}

static void QRE_MarkDirtyLight (rt_material_t *m)
{
	QRE_MarkDirtyInternal (m, false, true);
}

static void QRE_MarkDirtyFull (rt_material_t *m)
{
	QRE_MarkDirtyInternal (m, true, false);
}

static void QRE_FlushDirty (void)
{
	static double last_flush = 0.0;
	double        now = Sys_DoubleTime ();
	qboolean      full = false;
	qboolean      lights = false;
	int           i;

	if (qre.dirty_count == 0)
		return;

	if (QR_GUI_Ready () && QR_GUI_AnyItemActive () && (now - last_flush) < 0.25)
		return;

	last_flush = now;

	texmgr_live_material_replaced = false;

	for (i = 0; i < qre.dirty_count; i++)
	{
		rt_material_t *mat;

		TexMgr_ReloadImagesForMaterial (qre.dirty[i], qre.dirty_full[i]);

		if (qre.dirty_full[i])
			full = true;

		if (qre.dirty_light[i])
			lights = true;

		mat = RT_MAT_Find (qre.dirty[i]);
		if (mat && mat->is_light)
			lights = true;
	}

	if (texmgr_live_material_replaced)
		full = true;

	qre.dirty_count = 0;
	memset (qre.dirty_full, 0, sizeof (qre.dirty_full));
	memset (qre.dirty_light, 0, sizeof (qre.dirty_light));

	if (full)
	{
		RT_InvalidateSurfacePackCache ();
		Atomic_StoreUInt32 (&rt_require_static_submit, true);
	}
	if (lights)
		Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
}

static void QRE_ReapplyTouched (void)
{
	int i;

	qre.dirty_count = 0;
	memset (qre.dirty_full, 0, sizeof (qre.dirty_full));
	memset (qre.dirty_light, 0, sizeof (qre.dirty_light));
	for (i = 0; i < qre.touched_count; i++)
	{
		// by texture name: Cancel/Exit drop a material the editor had created,
		// and the texture still has to be re-synthesized without it
		TexMgr_ReloadImagesForTextureName (qre.touched[i]);
	}
	// the touched names are kept: they are the session's own list, and the
	// session file is rewritten from them when Cancel reverts the values

	RT_InvalidateSurfacePackCache ();
	Atomic_StoreUInt32 (&rt_require_static_submit, true);
	Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
}

// A material created by the editor becomes part of the live global list on the
// first change, so the synthesis (RT_MAT_Find) can see it. The detached
// defaults are qre.tmp_mat and the qre.extra frames of a model pick.
static qboolean QRE_IsDetached (const rt_material_t *m)
{
	return m == &qre.tmp_mat ||
	       ((uintptr_t) m >= (uintptr_t) &qre.extra[0] &&
	        (uintptr_t) m < (uintptr_t) &qre.extra[QRE_GROUP_MAX]);
}

static void QRE_EnsureLive (int g)
{
	rt_material_t *m = qre.group[g];
	rt_material_t *existing;
	int            idx;

	if (!QRE_IsDetached (m))
		return;
	if (m == &qre.tmp_mat && qre.tmp_appended)
		return;

	existing = RT_MAT_Find (m->name);
	if (existing)
	{
		if (m == &qre.tmp_mat)
			qre.tmp_appended = true;
		qre.group[g] = existing;
		return;
	}

	idx = RT_MAT_AppendGlobal (m);
	if (idx >= 0)
	{
		if (m == &qre.tmp_mat)
			qre.tmp_appended = true;
		qre.group[g] = RT_MAT_GetList (RT_MAT_LIST_GLOBAL, NULL) + idx;
	}
	else
	{
		QRE_Notify ("cannot create a material: the list is full");
	}
}

// ---------------------------------------------------------------------------
// Parameter access
// ---------------------------------------------------------------------------

static void QRE_GetColor (const rt_material_t *m, int param, qboolean *enabled, float *rgb)
{
	// color_emissive and sss are lists; the single colours are light_color, glass_color and sss_color
	if (param == PARAM_GLASS_COLOR)
	{
		*enabled = true; // the filter has no off switch: white leaves the pane clear
		VectorCopy (m->glass_color, rgb);
		return;
	}
	if (param == PARAM_SSS_COLOR)
	{
		*enabled = true;
		VectorCopy (m->sss_color, rgb);
		return;
	}

	*enabled = m->has_light_color;
	VectorCopy (m->light_color, rgb);
}

static void QRE_SetColorEnabled (int g, int param, qboolean enabled)
{
	QRE_EnsureLive (g);
	rt_material_t *m = qre.group[g];

	if (param == PARAM_GLASS_COLOR)
	{
		// disabling the filter means the neutral white, not a separate flag
		if (!enabled)
		{
			m->glass_color[0] = 1.0f;
			m->glass_color[1] = 1.0f;
			m->glass_color[2] = 1.0f;
		}
		QRE_MarkDirtyFull (m); // the colour rides the uploaded geometry
		return;
	}
	if (param == PARAM_SSS_COLOR)
	{
		if (!enabled)
		{
			m->sss_color[0] = 1.0f;
			m->sss_color[1] = 0.35f;
			m->sss_color[2] = 0.2f;
		}
		QRE_MarkDirtyFull (m);
		return;
	}

	m->has_light_color = enabled;
	QRE_MarkDirtyLight (m);
}

static void QRE_SetColorChannel (int g, int param, int channel, float value)
{
	QRE_EnsureLive (g);
	rt_material_t *m = qre.group[g];

	if (param == PARAM_GLASS_COLOR)
	{
		m->glass_color[channel] = value;
		QRE_MarkDirtyFull (m); // the colour rides the uploaded geometry
		return;
	}
	if (param == PARAM_SSS_COLOR)
	{
		m->sss_color[channel] = value;
		QRE_MarkDirtyFull (m);
		return;
	}

	m->has_light_color = true;
	m->light_color[channel] = value;
	QRE_MarkDirtyLight (m);
}

static float QRE_GetLightShaftFloat (const rt_material_t *m, int param)
{
	switch (param)
	{
	case PARAM_LSHAFTS_POWER:   return m->light_shafts_power;
	case PARAM_LSHAFTS_DIST:    return m->light_shafts_distance;
	case PARAM_LSHAFTS_FALLOFF: return m->light_shafts_falloff;
	case PARAM_SSS_STRENGTH:    return m->sss_strength;
	case PARAM_SSS_RADIUS:      return m->sss_radius;
	case PARAM_PARALLAX:        return m->parallax_scale;
	default:                    return 0.0f;
	}
}

static float QRE_GetFloat (const rt_material_t *m, int param)
{
	switch (param)
	{
	case PARAM_TSCALE_U: return m->texture_scale_u;
	case PARAM_TSCALE_V: return m->texture_scale_v;
	case PARAM_TOFFS_U:  return m->texture_offset_u;
	case PARAM_TOFFS_V:  return m->texture_offset_v;
	case PARAM_BUMP:     return m->bump_scale;
	case PARAM_ROUGH:    return m->roughness_override;
	case PARAM_METAL:    return m->metalness_factor;
	case PARAM_BASEF:    return m->base_factor;
	case PARAM_TRANSPARENCY: return m->transparency;
	case PARAM_GLASS_IOR: return m->glass_ior;
	case PARAM_GLASS_THICKNESS: return m->glass_thickness;
	case PARAM_LBRIGHT:  return m->light_brightness;
	case PARAM_EFACTOR:  return m->emissive_factor;
	// the shown value is the effective one: an unauthored focus is no cone (a
	// projector uses its 45-degree default), an unauthored soft edge is the
	// engine's own default, a tenth of the focus angle
	case PARAM_EFOCUS:
		if (m->emissive_focus > 0.0f)
			return m->emissive_focus;
		return m->emissive_projector ? 45.0f : 0.0f;
	case PARAM_ESOFT:
		if (m->emissive_focus_soft >= 0.0f)
			return m->emissive_focus_soft;
		return m->emissive_projector ? 45.0f
		                             : (m->emissive_focus > 0.0f ? m->emissive_focus * 0.1f : 0.0f);
	default:             return QRE_GetLightShaftFloat (m, param);
	}
}

static int QRE_GetInt (const rt_material_t *m, int param)
{
	switch (param)
	{
	case PARAM_EBLEND:  return m->emissive_blend;
	case PARAM_MATTYPE: return m->material_glass ? 1 : (m->material_water ? 2 : 0);
	default:            return 0; // the per-block controls are edited inside QRE_EmissiveEditor
	}
}

static qboolean QRE_GetBool (const rt_material_t *m, int param)
{
	switch (param)
	{
	case PARAM_ISLIGHT:    return m->is_light;
	case PARAM_EPROJ:      return m->emissive_projector;
	case PARAM_LSHAFTS:    return m->light_shafts;
	case PARAM_CEMIS:      return m->has_color_emissive;
	case PARAM_CSSS:       return m->has_sss_blocks;
	case PARAM_LSTYLES:    return m->light_styles;
	case PARAM_METALALPHA: return m->metalness_from_normal_alpha;
	case PARAM_MIRROR:     return m->mirror;
	case PARAM_EXACTN:     return m->exact_normals;
	case PARAM_FRAST:      return m->force_rasterize;
	default:               return false;
	}
}

static const char *QRE_GetText (const rt_material_t *m, int param)
{
	switch (param)
	{
	case PARAM_BASE:     return m->filename_base;
	case PARAM_NORMALS:  return m->filename_normals;
	case PARAM_HEIGHT:   return m->filename_height;
	case PARAM_EMISSIVE: return m->filename_emissive;
	case PARAM_OVERLAY:  return m->filename_overlay;
	case PARAM_GLOSS:    return m->filename_gloss;
	case PARAM_SSS_TEX:  return m->filename_sss;
	default:             return "";
	}
}

static void QRE_SetLightShaftFloat (rt_material_t *m, int param, float value)
{
	if (!isfinite (value))
		value = 0.0f;
	switch (param)
	{
	case PARAM_LSHAFTS_POWER:   m->light_shafts_power = CLAMP (0.0f, value, 16.0f); break;
	case PARAM_LSHAFTS_DIST:    m->light_shafts_distance = CLAMP (0.0f, value, 25.0f); break;
	case PARAM_LSHAFTS_FALLOFF: m->light_shafts_falloff = CLAMP (0.0f, value, 4.0f); break;
	case PARAM_SSS_STRENGTH:
		m->sss_strength = CLAMP (0.0f, value, 1.0f);
		m->has_sss_strength = true;
		break;
	case PARAM_SSS_RADIUS:
		m->sss_radius = CLAMP (0.0f, value, 1.0f);
		break;
	case PARAM_PARALLAX:
		m->parallax_scale = CLAMP (0.0f, value, 0.25f);
		break;
	default:                    break;
	}
}

static qboolean QRE_IsFullDirtyFloatParam (int param)
{
	switch (param)
	{
	case PARAM_GLASS_IOR:
	case PARAM_GLASS_THICKNESS:
	case PARAM_EFACTOR:
	case PARAM_LSHAFTS_POWER:
	case PARAM_LSHAFTS_DIST:
	case PARAM_LSHAFTS_FALLOFF:
	case PARAM_SSS_STRENGTH:
	case PARAM_SSS_RADIUS:
	case PARAM_PARALLAX:
	case PARAM_TSCALE_U:
	case PARAM_TSCALE_V:
	case PARAM_TOFFS_U:
	case PARAM_TOFFS_V:
		return true;
	default:
		return false;
	}
}

static void QRE_MarkFloatDirty (rt_material_t *m, int param)
{
	if (param == PARAM_LBRIGHT || param == PARAM_EFOCUS || param == PARAM_ESOFT)
		QRE_MarkDirtyLight (m);
	else if (QRE_IsFullDirtyFloatParam (param))
		QRE_MarkDirtyFull (m);
	else
		QRE_MarkDirty (m);
}

static void QRE_SetFloat (int g, int param, float value)
{
	QRE_EnsureLive (g);
	rt_material_t *m = qre.group[g];

	switch (param)
	{
	case PARAM_TSCALE_U: m->texture_scale_u = value; break;
	case PARAM_TSCALE_V: m->texture_scale_v = value; break;
	case PARAM_TOFFS_U:  m->texture_offset_u = value; break;
	case PARAM_TOFFS_V:  m->texture_offset_v = value; break;
	case PARAM_BUMP:     m->bump_scale = value; break;
	case PARAM_ROUGH:
		// 0 is not a pin: it clears the override, so the gloss map drives the
		// roughness again (the row cannot show the difference otherwise)
		if (value > 0.0f)
		{
			m->roughness_override = value;
			m->has_roughness_override = true;
		}
		else
		{
			m->roughness_override = 0.0f;
			m->has_roughness_override = false;
		}
		break;
	case PARAM_METAL:    m->metalness_factor = value; m->has_metalness_factor = true; break;
	case PARAM_BASEF:
		if (isnan (value))
			value = 1.0f;
		m->base_factor = CLAMP (0.0f, value, 4.0f);
		break;
	case PARAM_LBRIGHT:  m->light_brightness = value; break;
	case PARAM_EFACTOR:  m->emissive_factor = value; break;
	case PARAM_EFOCUS:   m->emissive_focus = value > 0.0f ? value : -1.0f; break;
	case PARAM_ESOFT:    m->emissive_focus_soft = value; break;
	case PARAM_TRANSPARENCY:
		if (isnan (value))
			value = 1.0f;
		m->transparency = CLAMP (0.0f, value, 1.0f);
		break;
	case PARAM_GLASS_IOR:
		if (isnan (value) || value < 0.0f)
			value = 0.0f;
		// the loader snaps an authored index in (0,1) to 1.0 (rt_material.c),
		// so the setter does the same and the value round-trips; 0 stays 0
		// (no authored index: the engine's rt_refr_glass)
		else if (value > 0.0f && value < 1.0f)
			value = 1.0f;
		m->glass_ior = CLAMP (0.0f, value, 5.0f);
		break;
	case PARAM_GLASS_THICKNESS:
		if (isnan (value) || value < 0.0f)
			value = 0.0f;
		m->glass_thickness = CLAMP (0.0f, value, 64.0f);
		break;
	default:             QRE_SetLightShaftFloat (m, param, value); break;
	}

	QRE_MarkFloatDirty (m, param);
}

static void QRE_SetInt (int g, int param, int value)
{
	switch (param)
	{
	case PARAM_EBLEND:
	{
		rt_material_t *m;

		QRE_EnsureLive (g);
		m = qre.group[g];
		m->emissive_blend = value;
		QRE_MarkDirtyFull (m);
		break;
	}
	case PARAM_MATTYPE:
	{
		rt_material_t *m;

		QRE_EnsureLive (g);
		m = qre.group[g];
		m->material_glass = (value == 1) ? true : false;
		m->material_water = (value == 2) ? true : false;
		QRE_MarkDirtyFull (m);
		break;
	}
	default:
		break; // the per-block controls are edited inside QRE_EmissiveEditor
	}
}

static void QRE_SetSssBlocksEnabled (rt_material_t *m, qboolean value)
{
	m->has_sss_blocks = value;
	if (value && !(m->sss_strength > 0.0f))
	{
		m->sss_strength = 1.0f;
		m->has_sss_strength = true;
	}
}

static void QRE_MarkBoolDirty (rt_material_t *m, int param)
{
	if (param == PARAM_ISLIGHT || param == PARAM_LSHAFTS || param == PARAM_CEMIS ||
	    param == PARAM_CSSS || param == PARAM_MIRROR || param == PARAM_LSTYLES)
		QRE_MarkDirtyFull (m);
	else if (param == PARAM_EPROJ)
		QRE_MarkDirtyLight (m);
	else
		QRE_MarkDirty (m);
}

static void QRE_SetBool (int g, int param, qboolean value)
{
	QRE_EnsureLive (g);
	rt_material_t *m = qre.group[g];

	switch (param)
	{
	case PARAM_ISLIGHT:    m->is_light = value; break;
	case PARAM_EPROJ:      m->emissive_projector = value; break;
	case PARAM_LSHAFTS:    m->light_shafts = value; break;
	case PARAM_CEMIS:      m->has_color_emissive = value; break;
	case PARAM_CSSS:       QRE_SetSssBlocksEnabled (m, value); break;
	case PARAM_LSTYLES:    m->light_styles = value; break;
	case PARAM_METALALPHA: m->metalness_from_normal_alpha = value; break;
	case PARAM_MIRROR:
		m->mirror = value;
		if (value && !m->material_glass && !m->material_water)
		{
			m->roughness_override = 0.0f;
			m->has_roughness_override = false;
		}
		break;
	case PARAM_EXACTN:     m->exact_normals = value; break;
	case PARAM_FRAST:      m->force_rasterize = value; break;
	default:               break;
	}

	QRE_MarkBoolDirty (m, param);
}

// The texture keys name files under the game directories: separators become
// forward slashes, a leading ./ or / is dropped, and an absolute path inside
// a game directory is made relative to it, the form the loader searches and
// the yaml carries.
static const char *QRE_ActiveGameName (void)
{
	const char *name = COM_SkipPath (com_gamedir);

	return name[0] ? name : GAMENAME;
}

static qboolean QRE_ModDirHasContent (const char *path)
{
	static const char *const markers[] = { "pak0.pak", "progs.dat", "csprogs.dat", "maps", "textures" };
	char                     probe[MAX_OSPATH];
	int                      i;

	for (i = 0; i < (int)countof (markers); i++)
	{
		if ((size_t)q_snprintf (probe, sizeof (probe), "%s/%s", path, markers[i]) >= sizeof (probe))
			continue;
		if (Sys_FileType (probe) == FS_ENT_FILE || Sys_FileType (probe) == FS_ENT_DIRECTORY)
			return true;
	}

	return false;
}

static void QRE_ActiveModDir (char *out, size_t outsize)
{
	const char *game = QRE_ActiveGameName ();
	char        path[MAX_OSPATH];
	char        probe[MAX_OSPATH];
	int         i;

	for (i = com_numbasedirs - 1; i >= 0; i--)
	{
		if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", com_basedirs[i], game) >= sizeof (path))
			continue;
		if ((size_t)q_snprintf (probe, sizeof (probe), "%s/textures", path) >= sizeof (probe))
			continue;
		if (Sys_FileType (probe) == FS_ENT_DIRECTORY)
		{
			q_strlcpy (out, path, outsize);
			return;
		}
	}

	for (i = com_numbasedirs - 1; i >= 0; i--)
	{
		if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", com_basedirs[i], game) >= sizeof (path))
			continue;
		if (QRE_ModDirHasContent (path))
		{
			q_strlcpy (out, path, outsize);
			return;
		}
	}

	q_strlcpy (out, com_gamedir, outsize);
}

static void QRE_StripRootPrefix (char *path, const char *prefix)
{
	char   norm[MAX_OSPATH];
	size_t len;
	size_t i;

	q_strlcpy (norm, prefix, sizeof (norm));
	for (i = 0; norm[i]; i++)
	{
		if (norm[i] == '\\')
			norm[i] = '/';
	}
	len = strlen (norm);
	while (len > 0 && norm[len - 1] == '/')
		norm[--len] = '\0';

	if (len == 0 || strlen (path) <= len + 1 || path[len] != '/')
		return;
	if (!q_strncasecmp (path, norm, len))
	{
		const char *rest = path + len + 1;

		while (*rest == '/')
			rest++;
		memmove (path, rest, strlen (rest) + 1);
	}
}

static void QRE_NormalizeTexturePath (char *path)
{
	const char *game = QRE_ActiveGameName ();
	char        candidate[MAX_OSPATH];
	char       *src = path;
	char       *dst = path;
	int         i;

	while (*src == ' ' || *src == '\t')
		src++;
	if (src[0] == '.' && (src[1] == '/' || src[1] == '\\'))
		src += 2;

	for (; *src; src++)
		*dst++ = (*src == '\\') ? '/' : *src;
	*dst = '\0';

	// Strip matching game directory prefixes before checking for leading '/',
	// so POSIX absolute paths inside a game dir become relative while paths
	// outside game dirs keep their leading '/' and fail QRE_TexturePathAbsolute.
	QRE_StripRootPrefix (path, com_gamedir);
	for (i = 0; i < com_numbasedirs; i++)
	{
		if ((size_t)q_snprintf (candidate, sizeof (candidate), "%s/%s", com_basedirs[i], game) >= sizeof (candidate))
			continue;
		QRE_StripRootPrefix (path, candidate);
	}
}

static qboolean QRE_TexturePathAbsolute (const char *path)
{
	return path[0] == '/' ||
	       (((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z')) &&
	        path[1] == ':');
}

static qboolean QRE_TexturePathExists (const char *path)
{
	static const char *const exts[] = { "tga", "jpg", "jpeg", "png" };
	char                     name[MAX_QPATH];
	const char              *dot = strrchr (path, '.');
	int                      i;

	if (dot && dot[1])
		return COM_FileExists (path, NULL);

	for (i = 0; i < (int)countof (exts); i++)
	{
		q_snprintf (name, sizeof (name), "%s.%s", path, exts[i]);
		if (COM_FileExists (name, NULL))
			return true;
	}

	return false;
}

static void QRE_TextureErrorClear (void)
{
	qre.texture_error_text[0] = '\0';
	qre.texture_error_reason[0] = '\0';
	qre.texture_error_group = -1;
	qre.texture_error_param = -1;
}

static void QRE_TextureErrorSet (int g, int p, const char *text, const char *reason)
{
	qre.texture_error_group = g;
	qre.texture_error_param = p;
	q_strlcpy (qre.texture_error_text, text, sizeof (qre.texture_error_text));
	q_strlcpy (qre.texture_error_reason, reason, sizeof (qre.texture_error_reason));
}

static qboolean QRE_TextureErrorActive (int g, int p)
{
	return qre.texture_error_text[0] != '\0' &&
	       qre.texture_error_group == g &&
	       qre.texture_error_param == p;
}

static void QRE_SetTextDirect (int g, int param, const char *value)
{
	rt_material_t *m;
	char           path[MAX_OSPATH];

	q_strlcpy (path, value, sizeof (path));
	QRE_NormalizeTexturePath (path);

	QRE_EnsureLive (g);
	m = qre.group[g];

	if (param == PARAM_BASE && strcmp (m->filename_base, path))
	{
		m->color_emissive_count = 0;
		m->has_color_emissive = false;
		memset (m->color_emissive, 0, sizeof (m->color_emissive));
		m->sss_block_count = 0;
		m->has_sss_blocks = false;
		for (int i = 0; i < RT_MAT_MAX_SSS_BLOCKS; i++)
			m->sss_blocks[i] = (rt_sss_block_t){0};
		if (g >= 0 && g < QRE_GROUP_MAX)
		{
			qre.luma_sel[g] = -1;
			qre.sss_sel[g] = -1;
		}
	}

	switch (param)
	{
	case PARAM_BASE:     q_strlcpy (m->filename_base, path, sizeof (m->filename_base)); break;
	case PARAM_NORMALS:  q_strlcpy (m->filename_normals, path, sizeof (m->filename_normals)); break;
	case PARAM_HEIGHT:   q_strlcpy (m->filename_height, path, sizeof (m->filename_height)); break;
	case PARAM_EMISSIVE: q_strlcpy (m->filename_emissive, path, sizeof (m->filename_emissive)); break;
	case PARAM_OVERLAY:  q_strlcpy (m->filename_overlay, path, sizeof (m->filename_overlay)); break;
	case PARAM_GLOSS:    q_strlcpy (m->filename_gloss, path, sizeof (m->filename_gloss)); break;
	case PARAM_SSS_TEX:
		q_strlcpy (m->filename_sss, path, sizeof (m->filename_sss));
		if (path[0] && !(m->sss_strength > 0.0f))
		{
			m->sss_strength = 1.0f;
			m->has_sss_strength = true;
		}
		break;
	default:             break;
	}
	QRE_TextureErrorClear ();
	QRE_MarkDirtyFull (m);
}

static void QRE_SetTextHost (int g, int param, const char *value)
{
	char path[MAX_OSPATH];
	char active[MAX_OSPATH];

	q_strlcpy (path, value, sizeof (path));
	QRE_NormalizeTexturePath (path);

	if (!q_strcasecmp (path, "NONE"))
		path[0] = '\0';

	// A path that stays absolute points outside the game directories, where
	// the material loader cannot find it: keep the current value and say so.
	if (QRE_TexturePathAbsolute (path))
	{
		QRE_ActiveModDir (active, sizeof (active));
		QRE_TextureErrorSet (g, param, path, "texture must be inside the game directories");
		QRE_Notify ("the texture must be inside %s", active);
		return;
	}

	if (strlen (path) >= MAX_QPATH)
	{
		QRE_TextureErrorSet (g, param, path, "texture path is too long");
		QRE_Notify ("the texture path is too long");
		return;
	}

	if (path[0] && !QRE_TexturePathExists (path) && !TexMgr_TextureNameExists (path) &&
	    !RT_MAT_Find (path) && !QRE_TextureBrowserHasName (path))
	{
		QRE_TextureErrorSet (g, param, path, "texture not found");
		QRE_Notify ("texture not found: %s", path);
		return;
	}

	QRE_SetTextDirect (g, param, path);
}

static void QRE_SetText (int g, int param, const char *value)
{
	if (Tasks_IsWorker ())
	{
		QRE_QueueTexture (g, param, value);
		return;
	}

	QRE_SetTextHost (g, param, value);
}

// ---------------------------------------------------------------------------
// Host actions (applied on the main thread)
// ---------------------------------------------------------------------------
// The panel is drawn by the SCR_DrawGUI task, but the cvars, the command buffer,
// the cursor and the file dialog are host state, and the frame's render tasks
// read cvars concurrently (a System-tab slider and R_DrawWorldTask must not race
// on a cvar string). Every mutation the editor makes from a task is recorded
// here and applied by QR_Editor_FlushDirty on the main thread before the frame
// graph; on the main thread the same calls run directly, so console and
// map-change paths keep their ordering.

#define QRE_ACTIONS_MAX       256
#define QRE_ACTION_VALUE_MAX  320

typedef struct
{
	char         key[MAX_QPATH * 2 + 32];
	char         mat_name[MAX_QPATH];
	char         filename_base[MAX_QPATH];
	gltexture_t *pick_glt;
	gltexture_t *frame_tex;
} qre_preview_req_t;

static struct
{
	struct
	{
		char name[MAX_QPATH];
		char value[QRE_ACTION_VALUE_MAX];
	} sets[QRE_ACTIONS_MAX];
	int               set_count;
	char              cbuf[QRE_ACTIONS_MAX][QRE_ACTION_VALUE_MAX];
	int               cbuf_count;
	int               cursor_mode; // -1 none, 0 panel off, 1 panel on
	qboolean          cursor_reclaim; // the panel came back from the console: grab the cursor again
	int               pause_world; // -1 none, 0 running, 1 paused
	int               fog_enabled; // -1 none, 0 off, 1 on (CVAR_ROM via Cvar_SetROM)
	qboolean          fog_pending;
	float             fog_density;
	float             fog_color[3];
	int               sky_scope;   // -1 none, 0 global, 1 level
	int               start_mode;  // -1 none, QRE_MODE_MATERIAL / QRE_MODE_LIGHT
	qboolean          apply;
	qboolean          cancel;
	qboolean          session_save;
	qboolean          session_discard;
	qboolean          request_exit;
	qboolean          back_to_chooser;
	qboolean          stop;
	qboolean          stop_restore;
	int               browse_group;
	int               browse_param;
	qboolean          texture_pending;
	int               texture_group;
	int               texture_param;
	char              texture_value[MAX_OSPATH];
	qre_preview_req_t preview_reqs[QRE_PREVIEW_SLOTS];
	int               preview_req_count;
} qre_actions = {
	.cursor_mode = -1,
	.pause_world = -1,
	.fog_enabled = -1,
	.sky_scope = -1,
	.start_mode = -1,
	.browse_group = -1,
};

static void QRE_ResetActions (void)
{
	memset (&qre_actions, 0, sizeof (qre_actions));
	qre_actions.cursor_mode = -1;
	qre_actions.pause_world = -1;
	qre_actions.fog_enabled = -1;
	qre_actions.sky_scope = -1;
	qre_actions.start_mode = -1;
	qre_actions.browse_group = -1;
}

static void QRE_HostSetFogEnabled (qboolean enabled)
{
	if (Tasks_IsWorker ())
	{
		qre_actions.fog_enabled = enabled ? 1 : 0;
		return;
	}

	Cvar_SetROM ("fog_enabled", enabled ? "1" : "0");
}

static void QRE_HostSetFog (float density, float r, float g, float b)
{
	density = q_max (0.0f, density);
	r = CLAMP (0.0f, r, 1.0f);
	g = CLAMP (0.0f, g, 1.0f);
	b = CLAMP (0.0f, b, 1.0f);

	if (Tasks_IsWorker ())
	{
		qre_actions.fog_pending = true;
		qre_actions.fog_density = density;
		qre_actions.fog_color[0] = r;
		qre_actions.fog_color[1] = g;
		qre_actions.fog_color[2] = b;
		return;
	}

	qre_actions.fog_pending = false;
	Fog_Update (density, r, g, b, 0.0f);
}

static void QRE_ClearSunPlacement (void)
{
	cvar_t *var = Cvar_FindVar ("rt_sky_sun_edit");

	if (var && CVAR_TO_BOOL (*var))
		QR_Editor_HostCvarSet ("rt_sky_sun_edit", "0");
}

static void QRE_SetWorldPaused (qboolean paused)
{
	if (!Tasks_IsWorker ())
	{
		qre.pause_world = paused;
		sv.paused = paused;
		return;
	}

	qre_actions.pause_world = paused ? 1 : 0;
}

static void QRE_QueueTexture (int g, int p, const char *value)
{
	qre_actions.texture_pending = true;
	qre_actions.texture_group = g;
	qre_actions.texture_param = p;
	q_strlcpy (qre_actions.texture_value, value, sizeof (qre_actions.texture_value));
}

void QR_Editor_HostCvarSet (const char *name, const char *value)
{
	int i;

	if (!Tasks_IsWorker ())
	{
		Cvar_Set (name, value);
		return;
	}

	// a dragged slider writes the same name every frame: keep the last value
	for (i = 0; i < qre_actions.set_count; i++)
	{
		if (!strcmp (qre_actions.sets[i].name, name))
		{
			q_strlcpy (qre_actions.sets[i].value, value, sizeof (qre_actions.sets[i].value));
			return;
		}
	}

	if (qre_actions.set_count >= QRE_ACTIONS_MAX)
		return;

	q_strlcpy (qre_actions.sets[qre_actions.set_count].name, name, sizeof (qre_actions.sets[0].name));
	q_strlcpy (qre_actions.sets[qre_actions.set_count].value, value, sizeof (qre_actions.sets[0].value));
	qre_actions.set_count++;
}

void QR_Editor_HostCbufAddText (const char *text)
{
	if (!Tasks_IsWorker ())
	{
		Cbuf_AddText (text);
		return;
	}

	if (qre_actions.cbuf_count >= QRE_ACTIONS_MAX)
		return;

	q_strlcpy (qre_actions.cbuf[qre_actions.cbuf_count], text, QRE_ACTION_VALUE_MAX);
	qre_actions.cbuf_count++;
}

// The texture browser's catalog belongs to the host too: a task only names the
// field that asked for it.
static void QRE_QueueBrowse (int g, int p)
{
	if (!Tasks_IsWorker ())
	{
		QRE_OpenTextureBrowser (g, p);
		return;
	}

	qre_actions.browse_group = g;
	qre_actions.browse_param = p;
}

// ---------------------------------------------------------------------------
// Material group resolution (animation frames)
// ---------------------------------------------------------------------------

// Compares frames: the plain base first, then +N in ascending digit order.
static int QRE_CompareMats (const void *a, const void *b)
{
	const rt_material_t *ma = *(rt_material_t *const *)a;
	const rt_material_t *mb = *(rt_material_t *const *)b;
	int da = QRE_FrameDigit (ma->name);
	int db = QRE_FrameDigit (mb->name);

	if (da != db)
		return (da == -1) ? -1 : (db == -1) ? 1 : da - db;
	return strcmp (ma->name, mb->name);
}

// A detached default for one frame name of the picked texture: named exactly as
// the engine names that texture, so the first change to it resolves to it (the
// synthesis looks the texture's own name up).
static void QRE_AddDefaultName (const char *groupbase, const char *name)
{
	char base[MAX_QPATH];
	int  i;

	if (!name[0])
		return;

	RT_MAT_GroupBaseOf (name, base, sizeof (base));
	if (strcmp (base, groupbase))
		return; // not a frame of this ring

	for (i = 0; i < qre.group_count; i++)
	{
		if (!strcmp (qre.group[i]->name, name))
			return; // already shown (authored or added)
	}

	if (qre.extra_count >= QRE_GROUP_MAX)
		return;

	QRE_InitDefault (&qre.extra[qre.extra_count], name);
	qre.group[qre.group_count++] = &qre.extra[qre.extra_count++];
}

// Every frame the engine actually has for the picked texture: the "textures/+N"
// ring and the "progs/x.mdl:frameN" skins of a model or sprite. Without it a
// frame with no yaml entry opened one block named after the ring base -- a name
// no texture resolves to -- so editing it changed nothing on screen.
static void QRE_AddEngineFrames (const char *texname, const char *groupbase)
{
	char names[QRE_GROUP_MAX][MAX_QPATH];
	int  count = TexMgr_CollectGroupNames (texname, names, QRE_GROUP_MAX);
	int  i;

	for (i = 0; i < count && qre.group_count < QRE_GROUP_MAX; i++)
		QRE_AddDefaultName (groupbase, names[i]);
}

// Builds the group of materials for a texture name (all animation frames).
static void QRE_ResolveGroup (const char *texname)
{
	char groupbase[MAX_QPATH];
	int  pass, i, k;

	QRE_TextureErrorClear ();
	QRE_GroupBaseOf (texname, groupbase, sizeof (groupbase));

	qre.group_count = 0;
	qre.extra_count = 0;
	qre.tmp_appended = false;
	for (i = 0; i < QRE_GROUP_MAX; i++)
	{
		qre.luma_sel[i] = -1;
		qre.sss_sel[i] = -1;
	}

	// the map list wins over the global list for duplicate names
	for (pass = 0; pass < 2 && qre.group_count < QRE_GROUP_MAX; pass++)
	{
		int            count;
		rt_material_t *list = RT_MAT_GetList (pass == 0 ? RT_MAT_LIST_MAP : RT_MAT_LIST_GLOBAL, &count);

		for (i = 0; i < count && qre.group_count < QRE_GROUP_MAX; i++)
		{
			qboolean dup = false;

			if (!list[i].valid)
				continue;
			// A model's own base name is not a texture the engine has: only
			// its :frameN names resolve, so a stale base entry stays hidden
			// (for a texture ring the base is a real material and is shown).
			if (qre.pick_model && qre.pick_model->type != mod_brush &&
			    q_strcasecmp (texname, groupbase) != 0 &&
			    !q_strcasecmp (list[i].name, groupbase))
				continue;
			if (!QRE_NameInGroup (list[i].name, groupbase))
				continue;
			for (k = 0; k < qre.group_count; k++)
			{
				if (!strcmp (qre.group[k]->name, list[i].name))
				{
					dup = true;
					break;
				}
			}
			if (dup)
				continue;
			qre.group[qre.group_count++] = &list[i];
		}
	}

	// the frames the engine has but no material names yet get their own blocks
	QRE_AddEngineFrames (texname, groupbase);

	if (qre.group_count == 0)
	{
		// no material authored for this texture: edit a detached default one
		// that joins the global list on the first change
		QRE_InitDefault (&qre.tmp_mat, groupbase);
		qre.group[0] = &qre.tmp_mat;
		qre.group_count = 1;
	}
	else if (qre.group_count > 1)
	{
		qsort (qre.group, (size_t)qre.group_count, sizeof (qre.group[0]), QRE_CompareMats);
	}

	// mirror forces roughness_override to 0, and the synthesis gives it the last
	// word: a material loaded with both is shown (and saved) with the override
	// the renderer ignores taken out of the way
	for (i = 0; i < qre.group_count; i++)
	{
		if (qre.group[i]->mirror && !qre.group[i]->material_glass && !qre.group[i]->material_water &&
		    qre.group[i]->has_roughness_override)
		{
			qre.group[i]->roughness_override = 0.0f;
			qre.group[i]->has_roughness_override = false;
		}
	}
}

// Whether the open group is a model's or sprite's texture frames: those get the
// frame slider above them, a single section for the selected frame and the
// Copy/Paste row in its header.
static qboolean QRE_FrameGroup (void)
{
	if (!qre.pick_model || (qre.pick_model->type != mod_alias && qre.pick_model->type != mod_sprite))
		return false;

	return (qre.group_count > 0) ? true : false;
}

static qboolean QRE_GroupHasFrames (void)
{
	int i;

	for (i = 0; i < qre.group_count; i++)
	{
		if (QRE_FrameDigit (qre.group[i]->name) >= 0)
			return true;
	}

	return false;
}

static qboolean QRE_BrushFrames (void)
{
	return (qre.pick_ent != NULL && qre.pick_model != NULL &&
	        qre.pick_model == qre.pick_ent->model &&
	        qre.pick_model->type == mod_brush && QRE_GroupHasFrames ()) ? true : false;
}

// ---------------------------------------------------------------------------
// Picking
// ---------------------------------------------------------------------------

static qboolean QRE_PointInPolygon (const glpoly_t *poly, const vec3_t p, const vec3_t normal, float eps)
{
	int ax, ay, i, j, n;
	int inside = 0;

	if (fabsf (normal[0]) >= fabsf (normal[1]) && fabsf (normal[0]) >= fabsf (normal[2]))
	{
		ax = 1; ay = 2;
	}
	else if (fabsf (normal[1]) >= fabsf (normal[2]))
	{
		ax = 0; ay = 2;
	}
	else
	{
		ax = 0; ay = 1;
	}

	n = poly->numverts;
	for (i = 0, j = n - 1; i < n; j = i++)
	{
		float xi = poly->verts[i][ax], yi = poly->verts[i][ay];
		float xj = poly->verts[j][ax], yj = poly->verts[j][ay];

		if (((yi > p[ay]) != (yj > p[ay])) &&
		    (p[ax] < (xj - xi) * (p[ay] - yi) / (yj - yi) + xi))
			inside = !inside;
	}

	if (inside || eps <= 0.0f)
		return inside != 0;

	for (i = 0, j = n - 1; i < n; j = i++)
	{
		const float x0 = poly->verts[j][ax], y0 = poly->verts[j][ay];
		const float x1 = poly->verts[i][ax], y1 = poly->verts[i][ay];
		const float dx = x1 - x0, dy = y1 - y0;
		const float len2 = dx * dx + dy * dy;
		float       t, ex, ey;

		if (len2 <= 0.0f)
			continue;

		t = ((p[ax] - x0) * dx + (p[ay] - y0) * dy) / len2;
		if (t < 0.0f)
			t = 0.0f;
		else if (t > 1.0f)
			t = 1.0f;

		ex = p[ax] - (x0 + t * dx);
		ey = p[ay] - (y0 + t * dy);
		if (ex * ex + ey * ey <= eps * eps)
			return true;
	}

	return false;
}

// World -> model space for a rigid brush transform (rotation R, translation t):
// local = R^T * (world - t).
static void QRE_WorldToModel (const QrTransform *transform, const vec3_t world, vec3_t out)
{
	vec3_t d;
	int    i;

	for (i = 0; i < 3; i++)
		d[i] = world[i] - transform->matrix[i][3];

	for (i = 0; i < 3; i++)
		out[i] = transform->matrix[0][i] * d[0] + transform->matrix[1][i] * d[1] + transform->matrix[2][i] * d[2];
}

static void QRE_SurfacePlane (const msurface_t *s, vec3_t normal, float *dist)
{
	if (s->flags & SURF_PLANEBACK)
	{
		VectorSubtract (vec3_origin, s->plane->normal, normal);
		*dist = -s->plane->dist;
	}
	else
	{
		VectorCopy (s->plane->normal, normal);
		*dist = s->plane->dist;
	}
}

static void QRE_DirToModel (const QrTransform *transform, const vec3_t dir, vec3_t out)
{
	int i;

	for (i = 0; i < 3; i++)
		out[i] = transform->matrix[0][i] * dir[0]
		       + transform->matrix[1][i] * dir[1]
		       + transform->matrix[2][i] * dir[2];
}

#define QRE_PICK_POLY_EPS  0.05f

static msurface_t *QRE_RayModelSurface (qmodel_t *model, const QrTransform *transform, vec3_t start, vec3_t dir,
                                        float maxt, float *out_t, vec3_t out_impact)
{
	vec3_t      local, localdir;
	msurface_t *best = NULL;
	float       best_t = maxt;
	int         i;

	QRE_WorldToModel (transform, start, local);
	QRE_DirToModel (transform, dir, localdir);

	for (i = 0; i < model->nummodelsurfaces; i++)
	{
		msurface_t *s = &model->surfaces[model->firstmodelsurface + i];
		vec3_t      snormal, hit;
		float       sdist, den, t;
		glpoly_t   *p;

		if (!s->texinfo || !s->texinfo->texture)
			continue;
		if (s->flags & (SURF_DRAWSKY | SURF_NOTEXTURE))
			continue;

		QRE_SurfacePlane (s, snormal, &sdist);

		den = DotProduct (snormal, localdir);
		if (den >= 0.0f)
			continue;

		t = (sdist - DotProduct (snormal, local)) / den;
		if (t < 0.0f || t >= best_t)
			continue;

		VectorMA (local, t, localdir, hit);

		for (p = s->polys; p; p = p->next)
		{
			if (!QRE_PointInPolygon (p, hit, snormal, QRE_PICK_POLY_EPS))
				continue;

			best = s;
			best_t = t;
			break;
		}
	}

	if (!best)
		return NULL;

	if (out_t)
		*out_t = best_t;
	VectorMA (start, best_t, dir, out_impact);
	return best;
}

// The skin texture a model entity draws: the alias frame at the animation the
// renderer picked (it follows cl.time, which the editor freezes) or the sprite
// frame.
static gltexture_t *QRE_EntityTexture (entity_t *e)
{
	if (!e->model)
		return NULL;

	if (e->model->type == mod_alias)
	{
		aliashdr_t *hdr = (aliashdr_t *)Mod_Extradata (e->model);
		int         anim, skinnum;

		if (!hdr)
			return NULL;

		anim = (int)(cl.time * 10) & 3;
		skinnum = e->skinnum;
		if (skinnum < 0 || skinnum >= hdr->numskins)
			skinnum = 0;
		return hdr->gltextures[skinnum][anim];
	}

	if (e->model->type == mod_sprite)
	{
		mspriteframe_t *frame = R_GetSpriteFrame (e);

		return frame ? frame->gltexture : NULL;
	}

	return NULL;
}

static gltexture_t *QRE_BrushEntityTexture (entity_t *e, msurface_t *surf)
{
	texture_t *base;

	if (e->model == NULL || e->model->type != mod_brush || surf == NULL || surf->texinfo == NULL)
		return NULL;

	base = surf->texinfo->texture;
	if (base == NULL)
		return NULL;

	return R_TextureAnimation (base, e->frame)->gltexture;
}

// The texture frame the picked model, sprite or brush entity shows now: the
// frame the slider picked while the override is in place, and otherwise the
// texture the entity draws in the world.
static int QRE_ActiveFrame (void)
{
	if (qre.frame_backup_valid && qre.frame_backup_ent == qre.pick_ent)
		return qre.frame_tex;

	if (qre.pick_ent)
	{
		char         name[MAX_QPATH];
		gltexture_t *glt = QRE_EntityTexture (qre.pick_ent);

		if (glt == NULL && qre.pick_model != NULL && qre.pick_model == qre.pick_ent->model &&
		    qre.pick_model->type == mod_brush)
			glt = QRE_BrushEntityTexture (qre.pick_ent, qre.pick_surf);

		if (glt)
		{
			QRE_MaterialName (glt->name, name, sizeof (name));
			return QRE_FrameDigit (name);
		}
	}

	return -1;
}

static qboolean QRE_EntityInDynamicArray (const entity_t *e)
{
	if (!e || !cl.entities || cl.max_edicts <= 0)
		return false;
	if ((uintptr_t)e < (uintptr_t)cl.entities ||
	    (uintptr_t)e >= (uintptr_t)(cl.entities + cl.max_edicts))
		return false;
	return (((uintptr_t)e - (uintptr_t)cl.entities) % sizeof (entity_t)) == 0;
}

static qboolean QRE_EntityValid (const entity_t *e)
{
	int i;

	if (!e)
		return false;
	if (QRE_EntityInDynamicArray (e))
		return true;
	if (cl.static_entities && cl.num_statics > 0)
	{
		for (i = 0; i < cl.num_statics; i++)
		{
			if (cl.static_entities[i] == e)
				return true;
		}
	}
	return false;
}

static int QRE_EntityDebugIndex (const entity_t *e)
{
	return QRE_EntityInDynamicArray (e) ? (int)(e - cl.entities) : -1;
}

// The frame controls write into the picked entity -- its skin for a model, its
// frame for a sprite -- so the world shows the frame the panel edits. The value
// the entity had is kept once and given back when the panel stops driving it.
static void QRE_FrameOverrideRelease (qboolean restore_ent)
{
	if (!qre.frame_backup_valid)
		return;

	if (qre.frame_backup_is_brush)
	{
		R_SetTextureFrameOverride (NULL, -1);
	}
	else if (restore_ent && QRE_EntityValid (qre.frame_backup_ent))
	{
		if (qre.frame_backup_is_sprite)
			qre.frame_backup_ent->frame = qre.frame_backup_value;
		else
			qre.frame_backup_ent->skinnum = qre.frame_backup_value;
	}

	qre.frame_backup_valid = false;
	qre.frame_backup_ent = NULL;
}

static void QRE_FrameOverrideApply (void)
{
	const qboolean sprite = (qre.pick_model && qre.pick_model->type == mod_sprite) ? true : false;
	const qboolean brush = (qre.pick_model && qre.pick_model->type == mod_brush) ? true : false;

	if (!QRE_EntityValid (qre.pick_ent))
		return;

	if (!qre.frame_backup_valid)
	{
		qre.frame_backup_ent = qre.pick_ent;
		qre.frame_backup_is_sprite = sprite;
		qre.frame_backup_is_brush = brush;
		qre.frame_backup_value = (sprite || brush) ? qre.pick_ent->frame : qre.pick_ent->skinnum;
		qre.frame_backup_valid = true;
	}

	if (brush)
		R_SetTextureFrameOverride (qre.pick_ent, qre.frame_tex);
	else if (sprite)
		qre.pick_ent->frame = qre.frame_tex;
	else
		qre.pick_ent->skinnum = qre.frame_tex;
}

// A pick of a model or sprite starts the frame slider where the entity stands;
// the entity the previous pick drove gets its own value back first.
static void QRE_FramePickInit (void)
{
	QRE_FrameOverrideRelease (true);

	if (!QRE_FrameGroup () && !QRE_BrushFrames ())
	{
		qre.frame_tex = -1;
		return;
	}

	qre.frame_tex = QRE_ActiveFrame ();
	if (qre.frame_tex < 0)
		qre.frame_tex = 0;
}

// Moller-Trumbore: the fraction along the ray where it crosses the triangle,
// or -1. The direction is start->end scaled as the ray parameter.
static float QRE_RayTriangle (const vec3_t start, const vec3_t dir,
                              const vec3_t a, const vec3_t b, const vec3_t c)
{
	vec3_t e1, e2, p, t, q;
	float  det, inv, u, v, frac;

	VectorSubtract (b, a, e1);
	VectorSubtract (c, a, e2);
	CrossProduct (dir, e2, p);
	det = DotProduct (e1, p);
	if (fabsf (det) < 1e-8f)
		return -1.0f;
	inv = 1.0f / det;

	VectorSubtract (start, a, t);
	u = DotProduct (t, p) * inv;
	if (u < 0.0f || u > 1.0f)
		return -1.0f;

	CrossProduct (t, e1, q);
	v = DotProduct (dir, q) * inv;
	if (v < 0.0f || u + v > 1.0f)
		return -1.0f;

	frac = DotProduct (e2, q) * inv;
	return (frac >= 0.0f && frac <= 1.0f) ? frac : -1.0f;
}

// A ray against an entity's model bounds (a rigid transform about the origin;
// an alias model's bounds already carry its own scale and scale_origin).
// Returns the fraction along the ray, or -1 when it misses.
static float QRE_TraceEntityBox (entity_t *e, const vec3_t start, const vec3_t end)
{
	float       m[16];
	QrTransform transform;
	vec3_t      mins, maxs, local_start, local_dir;
	float       tmin = 0.0f, tmax = 1.0f;
	int         i;

	if (!e->model || (e->model->type != mod_alias && e->model->type != mod_sprite))
		return -1.0f;

	if (e->model->type == mod_sprite)
	{
		mspriteframe_t *frame = R_GetSpriteFrame (e);
		vec3_t          corners[4];
		vec3_t          dir;
		float           t1, t2;

		if (!frame)
			return -1.0f;

		// the quad the renderer draws, axes and all (R_CreateSpriteVertices)
		R_GetSpriteQuadCorners (e, frame, corners);

		VectorSubtract (end, start, dir);
		t1 = QRE_RayTriangle (start, dir, corners[0], corners[1], corners[2]);
		t2 = QRE_RayTriangle (start, dir, corners[0], corners[2], corners[3]);
		if (t1 < 0.0f || (t2 >= 0.0f && t2 < t1))
			t1 = t2;
		return t1;
	}

	VectorCopy (e->model->mins, mins);
	VectorCopy (e->model->maxs, maxs);

	// an alias model with empty bounds cannot be tested
	if (mins[0] == maxs[0] && mins[1] == maxs[1] && mins[2] == maxs[2])
		return -1.0f;

	IdentityMatrix (m);
	R_RotateForEntity (m, e->origin, e->angles);
	transform = RT_GetModelTransform (m);

	for (i = 0; i < 3; i++)
	{
		vec3_t ds, de;

		VectorSubtract (start, e->origin, ds);
		VectorSubtract (end, e->origin, de);

		// local is the transpose of the rigid rotation applied to the delta
		local_start[i] = transform.matrix[0][i] * ds[0]
		               + transform.matrix[1][i] * ds[1]
		               + transform.matrix[2][i] * ds[2];
		local_dir[i]   = transform.matrix[0][i] * (de[0] - ds[0])
		               + transform.matrix[1][i] * (de[1] - ds[1])
		               + transform.matrix[2][i] * (de[2] - ds[2]);
	}

	for (i = 0; i < 3; i++)
	{
		const float d = local_dir[i];

		if (fabsf (d) < 1e-6f)
		{
			if (local_start[i] < mins[i] || local_start[i] > maxs[i])
				return -1.0f;
		}
		else
		{
			float t1 = (mins[i] - local_start[i]) / d;
			float t2 = (maxs[i] - local_start[i]) / d;

			if (t1 > t2)
			{
				const float t = t1;

				t1 = t2;
				t2 = t;
			}
			if (t1 > tmin)
				tmin = t1;
			if (t2 < tmax)
				tmax = t2;
			if (tmin > tmax)
				return -1.0f;
		}
	}

	return tmin;
}

static qboolean QRE_TracePick (qmodel_t **out_model, msurface_t **out_surf, entity_t **out_ent, gltexture_t **out_glt)
{
	vec3_t      start, end, dir;
	float       best = 1.0f;
	qmodel_t   *bestmodel = NULL;
	msurface_t *bestsurf = NULL;
	entity_t   *bestent = NULL;
	qboolean    bestisentity = false;
	vec3_t      bestimpact = { 0, 0, 0 };

	if (!cl.worldmodel)
		return false;

	VectorCopy (r_origin, start);
	VectorMA (start, 8192.0f, vpn, end);
	VectorSubtract (end, start, dir);

	{
		QrTransform transform = RT_GetBrushModelMatrix (NULL);
		float       t;
		vec3_t      impact;
		msurface_t *surf = QRE_RayModelSurface (cl.worldmodel, &transform, start, dir, best, &t, impact);

		if (surf)
		{
			best = t;
			bestmodel = cl.worldmodel;
			bestsurf = surf;
			bestent = NULL;
			bestisentity = false;
			VectorCopy (impact, bestimpact);
			Con_DPrintf ("qr editor pick: candidate world surf %d t %.4f tex '%s'\n",
			             (int)(surf - cl.worldmodel->surfaces), t, surf->texinfo->texture->name);
		}
	}

	{
		int i;

		for (i = 1; i < cl.num_entities; i++)
		{
			entity_t   *e = &cl.entities[i];
			QrTransform transform;
			float       t;
			vec3_t      impact;
			msurface_t *surf;

			if (!e->model || e->model == cl.worldmodel || e->model->needload)
				continue;
			if (e->model->type != mod_brush)
				continue;
			if (e->alpha == ENTALPHA_ZERO)
				continue;

			transform = RT_GetBrushModelMatrix (e);
			surf = QRE_RayModelSurface (e->model, &transform, start, dir, best, &t, impact);
			if (!surf)
				continue;

			best = t;
			bestmodel = e->model;
			bestsurf = surf;
			bestent = e;
			bestisentity = false;
			VectorCopy (impact, bestimpact);
			Con_DPrintf ("qr editor pick: candidate ent %d model '%s' surf %d t %.4f tex '%s'\n",
			             i, e->model->name, (int)(surf - e->model->surfaces), t,
			             surf->texinfo->texture->name);
		}
	}

	{
		int i;

		for (i = 1; i < cl.num_entities; i++)
		{
			entity_t *e = &cl.entities[i];
			float     f;

			if (!e->model || e->model == cl.worldmodel)
				continue;
			if (e->model->type != mod_alias && e->model->type != mod_sprite)
				continue;
			if (e == &cl.viewent || i == cl.viewentity)
				continue;
			if (e->alpha == ENTALPHA_ZERO || !QRE_EntityTexture (e))
				continue;

			f = QRE_TraceEntityBox (e, start, end);
			if (f >= 0.0f && f < best)
			{
				best = f;
				bestent = e;
				bestmodel = e->model;
				bestsurf = NULL;
				bestisentity = true;
				Con_DPrintf ("qr editor pick: candidate ent %d model '%s' alias/sprite t %.4f\n",
				             i, e->model->name, f);
			}
		}
	}

	if (cl.static_entities && cl.num_statics > 0)
	{
		int i;

		for (i = 0; i < cl.num_statics; i++)
		{
			entity_t *e = cl.static_entities[i];

			if (!e || !e->model || e->model == cl.worldmodel || e->model->needload)
				continue;
			if (e->alpha == ENTALPHA_ZERO)
				continue;

			if (e->model->type == mod_brush)
			{
				QrTransform transform = RT_GetBrushModelMatrix (e);
				float       t;
				vec3_t      impact;
				msurface_t *surf = QRE_RayModelSurface (e->model, &transform, start, dir, best, &t, impact);

				if (surf)
				{
					best = t;
					bestmodel = e->model;
					bestsurf = surf;
					bestent = e;
					bestisentity = false;
					VectorCopy (impact, bestimpact);
					Con_DPrintf ("qr editor pick: candidate static %d model '%s' surf %d t %.4f tex '%s'\n",
					             i, e->model->name, (int)(surf - e->model->surfaces), t,
					             surf->texinfo->texture->name);
				}
			}
			else if ((e->model->type == mod_alias || e->model->type == mod_sprite) &&
			         QRE_EntityTexture (e))
			{
				float f = QRE_TraceEntityBox (e, start, end);

				if (f >= 0.0f && f < best)
				{
					best = f;
					bestent = e;
					bestmodel = e->model;
					bestsurf = NULL;
					bestisentity = true;
					Con_DPrintf ("qr editor pick: candidate static %d model '%s' alias/sprite t %.4f\n",
					             i, e->model->name, f);
				}
			}
		}
	}

	if (!bestmodel)
		return false;

	if (bestisentity)
	{
		gltexture_t *glt = QRE_EntityTexture (bestent);

		if (!glt)
			return false;

		*out_surf = NULL;
		*out_model = bestmodel;
		if (out_ent)
			*out_ent = bestent;
		if (out_glt)
			*out_glt = glt;
		Con_DPrintf ("qr editor pick: winner ent %d model '%s' alias/sprite t %.4f tex '%s'\n",
		             QRE_EntityDebugIndex (bestent), bestmodel->name, best, glt->name);
		return true;
	}

	if (!bestsurf)
		return false;
	*out_surf = bestsurf;

	VectorCopy (bestimpact, qre.pick_impact);

	*out_model = bestmodel;
	if (out_ent)
		*out_ent = bestent;
	if (out_glt)
		*out_glt = (*out_surf)->texinfo->texture->gltexture;
	Con_DPrintf ("qr editor pick: winner ent %d model '%s' surf %d t %.4f tex '%s'\n",
	             bestent ? QRE_EntityDebugIndex (bestent) : 0, bestmodel->name,
	             (int)(*out_surf - bestmodel->surfaces), best,
	             (*out_surf)->texinfo->texture->name);
	return true;
}

// The surface point under the crosshair right now, stored in qre.pick_impact.
// The light editor places and drags its lights on that point too, but its picks
// do not run the material trace (and the input path runs before the frame's
// pick), so its consumers ask for the impact themselves instead of requiring a
// pick of the same host frame.
static qboolean QRE_TraceImpact (void)
{
	qmodel_t    *model;
	msurface_t  *surf;
	entity_t    *ent;
	gltexture_t *glt;

	// An alias/sprite winner is a hit without a surface (the pick leaves
	// out_surf NULL and does not record an impact): the consumers keep their
	// own fallback instead of using a stale point.
	return QRE_TracePick (&model, &surf, &ent, &glt) && surf != NULL;
}

// ---------------------------------------------------------------------------
// The light editor's picking and wireframes
// ---------------------------------------------------------------------------

// The nearest light along the view ray, or -1.
static int QRE_LightUnderCrosshair (void)
{
	const rt_tracked_light_t *lights;
	int   count = 0, i, best = -1;
	float best_t = 1e30f;

	lights = RT_TRACK_Lights (&count);
	for (i = 0; i < count; i++)
	{
		vec3_t oc;
		float  b, c, disc, t;

		if (!lights[i].ready)
			continue;
		VectorSubtract (lights[i].position, r_origin, oc);
		b = DotProduct (oc, vpn);
		c = DotProduct (oc, oc) - lights[i].radius * lights[i].radius;
		disc = b * b - c;
		if (disc < 0.0f)
			continue;
		t = b - sqrtf (disc);
		if (t < 0.0f)
			t = b + sqrtf (disc);
		if (t < 0.0f)
			continue;
		if (t < best_t)
		{
			best_t = t;
			best = i;
		}
	}
	return best;
}

// The cursor mode: the panel is on screen and owns the cursor and the keyboard,
// and the camera stays where it stopped. Tab turns it on and off (from the
// flying side it arrives as a plain key, from the panel side through the SDL
// event hook), and picking a surface or a light turns it on too.
static void QRE_CursorMode (qboolean on)
{
	// the panel draws in a task while the cursor and the input grabs are host
	// state: a worker only records the request, the drain applies it
	if (Tasks_IsWorker ())
	{
		qre_actions.cursor_mode = on ? 1 : 0;
		return;
	}

	if (on == qre.panel_open)
		return;

	if (on)
	{
		QRE_CustomGizmoCancel ();
		QRE_CancelLightDrag ();
		qre.custom_placing = false;
		qre.custom_cloning = false;
		qre.hover_light = -1;

		qre.panel_open = true;
		QRE_ClearSunPlacement ();

		// The panel takes every key event (QR_Editor_GuiProcessEvent), so the
		// key-up of a key held while the panel opens never reaches Key_Event:
		// the movement button bits and keydown[] would stay set and drive the
		// flying camera after the panel closes. Synthesize the missing key-ups.
		Key_ClearStates ();
		QR_GUI_ClearInputState ();

		// free the cursor, keeping its motion events for ImGui
		IN_FreeCursorForGui ();
		SDL_ShowCursor (SDL_DISABLE);
		QR_GUI_SetMouseCursor (1);
	}
	else
	{
		QRE_ClosePanel ();
	}
}

// Applies what the editor recorded from a task: the main thread calls this
// before the frame graph (QR_Editor_FlushDirty), so the render tasks, the
// command buffer and the cursor see every edit of the previous frame.
static void QRE_DrainActions (void)
{
	int i;

	QRE_TextureBrowserPumpBuild ();
	QRE_TexturePreviewPump ();

	for (i = 0; i < qre_actions.set_count; i++)
		Cvar_Set (qre_actions.sets[i].name, qre_actions.sets[i].value);
	qre_actions.set_count = 0;

	if (qre_actions.fog_enabled >= 0)
	{
		const qboolean enabled = (qre_actions.fog_enabled != 0) ? true : false;

		qre_actions.fog_enabled = -1;
		Cvar_SetROM ("fog_enabled", enabled ? "1" : "0");
	}

	if (qre_actions.fog_pending)
	{
		const float density = qre_actions.fog_density;
		const float r = qre_actions.fog_color[0];
		const float g = qre_actions.fog_color[1];
		const float b = qre_actions.fog_color[2];

		qre_actions.fog_pending = false;
		Fog_Update (density, r, g, b, 0.0f);
	}

	for (i = 0; i < qre_actions.cbuf_count; i++)
		Cbuf_AddText (qre_actions.cbuf[i]);
	qre_actions.cbuf_count = 0;

	if (qre_actions.sky_scope >= 0)
	{
		const qboolean level = (qre_actions.sky_scope != 0) ? true : false;

		qre_actions.sky_scope = -1;
		RT_SkySettings_SetScope (level);
	}

	if (qre_actions.pause_world >= 0)
	{
		qre.pause_world = (qre_actions.pause_world != 0) ? true : false;
		sv.paused = qre.pause_world;
		qre_actions.pause_world = -1;
	}

	if (qre_actions.texture_pending)
	{
		const int g = qre_actions.texture_group;
		const int p = qre_actions.texture_param;

		qre_actions.texture_pending = false;
		if (g >= 0 && g < qre.group_count)
			QRE_SetTextHost (g, p, qre_actions.texture_value);
	}

	if (qre_actions.browse_group >= 0)
	{
		const int g = qre_actions.browse_group;
		const int p = qre_actions.browse_param;

		qre_actions.browse_group = -1;

		if (g < qre.group_count)
			QRE_OpenTextureBrowser (g, p);
	}

	if (qre_actions.start_mode >= 0)
	{
		const int mode = qre_actions.start_mode;

		qre_actions.start_mode = -1;
		if (qre.active)
			QRE_StartMode (mode);
	}

	if (qre_actions.apply)
	{
		qre_actions.apply = false;
		if (qre.active && !qre.choosing)
			QRE_Apply ();
	}

	if (qre_actions.cancel)
	{
		qre_actions.cancel = false;
		if (qre.active && !qre.choosing)
			QRE_Cancel ();
	}

	if (qre_actions.session_save)
	{
		qre_actions.session_save = false;
		if (qre.active && !qre.choosing)
			QRE_SessionSave ();
	}

	if (qre_actions.session_discard)
	{
		qre_actions.session_discard = false;
		if (qre.active && !qre.choosing)
			QRE_SessionDiscard ();
	}

	if (qre_actions.request_exit)
	{
		qre_actions.request_exit = false;
		if (qre.active)
			QRE_RequestExit ();
	}

	if (qre_actions.back_to_chooser)
	{
		qre_actions.back_to_chooser = false;
		if (qre.active)
			QRE_BackToChooser ();
	}

	if (qre_actions.cursor_mode >= 0)
	{
		const qboolean on = (qre_actions.cursor_mode != 0) ? true : false;

		qre_actions.cursor_mode = -1;
		QRE_CursorMode (on);
	}

	// Reclaim the ImGui cursor on the main thread when returning from the
	// console/menu OR if an external IN_Activate / same-frame toggle left SDL
	// relative mouse mode active while the panel/chooser/dialog owns the cursor.
	if (qre.active && qre.panel_open && key_dest == key_game &&
	    (qre_actions.cursor_reclaim || SDL_GetRelativeMouseMode () == SDL_TRUE))
	{
		QR_GUI_ClearInputState ();
		qre_actions.cursor_reclaim = false;
		IN_FreeCursorForGui ();
		SDL_ShowCursor (SDL_DISABLE);
		QR_GUI_SetMouseCursor (1);
	}
	else
	{
		qre_actions.cursor_reclaim = false;
	}

	// A reset-all runs here, on the host: it writes cvars, reloads the
	// materials and refreshes the config and the snapshots in the same frame,
	// which would all read the pre-reset state if it ran in a task.
	if (qre.reset_pending)
	{
		qre.reset_pending = false;
		QRE_ResetAll ();
	}

	if (qre.regen_pending)
	{
		qre.regen_pending = false;
		QRE_RegenerateLights ();
	}

	if (qre_actions.stop)
	{
		const qboolean restore = qre_actions.stop_restore;

		qre_actions.stop = false;
		QRE_StopEditor (restore);
	}

	if (qre.active && !qre.choosing)
		QRE_PreviewPump ();
	else
		qre_actions.preview_req_count = 0;
}

// Hover (flying) or select (fire button) a light by its wireframe.
static void QRE_DoLightPick (qboolean select)
{
	const rt_tracked_light_t *lights;
	int count = 0, index = QRE_LightUnderCrosshair ();

	if (!select)
	{
		qre.hover_light = index;
		return;
	}
	if (index < 0)
		return;

	lights = RT_TRACK_Lights (&count);
	if (index >= count)
		return;

	qre.sel_light = lights[index];
	qre.sel_light_valid = true;
	qre.hover_light = -1;
	q_strlcpy (qre.pick_name, qre.sel_light.name, sizeof (qre.pick_name));
	qre.pick_glt = NULL;
	qre.pick_surf = NULL;
	qre.pick_model = NULL;
	qre.pick_ent = NULL;

	Con_Printf ("qr light editor: picked light '%s' (%s)\n",
	            qre.sel_light.name[0] ? qre.sel_light.name : "(no emitter name)",
	            qre.sel_light.kind == RT_LIGHT_KIND_MATERIAL ? "material" :
	            qre.sel_light.kind == RT_LIGHT_KIND_DLIGHT ? "legacy dlight" :
	            qre.sel_light.kind == RT_LIGHT_KIND_CUSTOM ? "custom light" : "map light");

	// The picked light opens its own tab: an emitter light is edited in Entity,
	// an authored one in Custom, so the click lands on its rows.
	if (qre.sel_light.kind == RT_LIGHT_KIND_CUSTOM)
		qre.light_tab = 1;
	else
		qre.light_tab = 0;

	QRE_CursorMode (true);
}

// Keeps the selected light's live values in step with the frame's uploads.
static void QRE_RefreshSelectedLight (void)
{
	const rt_tracked_light_t *lights;
	int count = 0, i;

	if (!qre.sel_light_valid)
		return;

	lights = RT_TRACK_Lights (&count);
	for (i = 0; i < count; i++)
	{
		if (!lights[i].ready)
			continue;
		if (lights[i].uniqueID == qre.sel_light.uniqueID && lights[i].kind == qre.sel_light.kind)
		{
			qre.sel_light = lights[i];
			q_strlcpy (qre.pick_name, qre.sel_light.name, sizeof (qre.pick_name));
			return;
		}
	}
}

static qboolean QRE_WorldToScreen (const vec3_t p, float *out_x, float *out_y);
static void     QRE_DrawGizmoArrows (void);

static float QRE_DepthToCamera (const vec3_t p)
{
	vec3_t forward, right, up, d;

	AngleVectors (r_refdef.viewangles, forward, right, up);
	VectorSubtract (p, r_refdef.vieworg, d);
	return DotProduct (d, forward);
}

static float QRE_PixelsPerUnit (float depth)
{
	const float deg2rad = 3.14159265f / 180.0f;
	const float tan_x = tanf (r_refdef.fov_x * deg2rad * 0.5f);

	if (depth <= 0.0f || tan_x <= 0.0f)
		return 0.0f;

	return (float)glwidth * 0.5f / (depth * tan_x);
}

#define QRE_CUSTOM_GLYPH_SEGS 10

#define QRE_SPOT_CONE_LEN 96.0f
#define QRE_SPOT_CONE_SEGS 24
#define QRE_SPOT_CONE_RAYS 6

static void QRE_DrawSpotCone (const vec3_t pos, const vec3_t dir_in, float angle_deg, uint32_t color)
{
	const float deg2rad = 3.14159265f / 180.0f;
	vec3_t      dir, up, side, rim[QRE_SPOT_CONE_SEGS];
	float       angle, radius, xy[4];
	int         i, r;

	angle = CLAMP (0.0f, angle_deg * deg2rad, 89.5f * deg2rad);
	radius = QRE_SPOT_CONE_LEN * tanf (angle);

	VectorCopy (dir_in, dir);
	VectorNormalize (dir);

	if (fabsf (dir[2]) < 0.9f)
	{
		up[0] = up[1] = 0.0f;
		up[2] = 1.0f;
	}
	else
	{
		up[0] = 1.0f;
		up[1] = up[2] = 0.0f;
	}

	CrossProduct (dir, up, side);
	VectorNormalize (side);
	CrossProduct (side, dir, up);

	for (i = 0; i < QRE_SPOT_CONE_SEGS; i++)
	{
		const float a = 2.0f * 3.14159265f * (float)i / (float)QRE_SPOT_CONE_SEGS;
		const float cs = cosf (a), sn = sinf (a);
		int         j;

		for (j = 0; j < 3; j++)
		{
			rim[i][j] = pos[j] + dir[j] * QRE_SPOT_CONE_LEN
			          + (side[j] * cs + up[j] * sn) * radius;
		}
	}

	for (r = 0; r < QRE_SPOT_CONE_RAYS; r++)
	{
		const int i0 = r * QRE_SPOT_CONE_SEGS / QRE_SPOT_CONE_RAYS;
		float     x0, y0, x1, y1;

		if (!QRE_WorldToScreen (pos, &x0, &y0))
			break;
		if (!QRE_WorldToScreen (rim[i0], &x1, &y1))
			continue;

		xy[0] = x0;
		xy[1] = y0;
		xy[2] = x1;
		xy[3] = y1;
		QR_GUI_DrawPolyline (xy, 2, color, 2.0f);
	}

	for (i = 0; i < QRE_SPOT_CONE_SEGS; i++)
	{
		const int j = (i + 1) % QRE_SPOT_CONE_SEGS;
		float     x0, y0, x1, y1;

		if (!QRE_WorldToScreen (rim[i], &x0, &y0))
			continue;
		if (!QRE_WorldToScreen (rim[j], &x1, &y1))
			continue;

		xy[0] = x0;
		xy[1] = y0;
		xy[2] = x1;
		xy[3] = y1;
		QR_GUI_DrawPolyline (xy, 2, color, 2.0f);
	}
}

static void QRE_DrawLightWireframes (void)
{
	const rt_tracked_light_t *lights;
	const rt_custom_light_t  *custom;
	const float               deg2rad = 3.14159265f / 180.0f;
	int                       count = 0, custom_count = 0, i;

	lights = RT_TRACK_Lights (&count);
	custom = RT_CustomLights (&custom_count);

	for (i = 0; i < count; i++)
	{
		const rt_tracked_light_t *l = &lights[i];
		uint32_t                  color;
		float                     cx, cy, depth, scale;

		if (!l->ready)
			continue;
		if (!QRE_WorldToScreen (l->position, &cx, &cy))
			continue;

		depth = QRE_DepthToCamera (l->position);
		scale = QRE_PixelsPerUnit (depth);

		if (qre.sel_light_valid && l->uniqueID == qre.sel_light.uniqueID && l->kind == qre.sel_light.kind)
			color = RT_PackColorToUint32 (255, 255, 255, 255);
		else if (i == qre.hover_light)
			color = RT_PackColorToUint32 (255, 214, 64, 255);
		else
			color = RT_PackColorToUint32 (0, 255, 255, 200);

		QR_GUI_DrawCircle (cx, cy, l->radius * scale, color, 2.0f);

		if (l->kind == RT_LIGHT_KIND_CUSTOM)
		{
			float xy[(QRE_CUSTOM_GLYPH_SEGS + 1) * 2];
			vec3_t dvec;
			float  dist, radius;
			int    g;

			VectorSubtract (l->position, r_refdef.vieworg, dvec);
			dist = sqrtf (DotProduct (dvec, dvec));
			radius = CLAMP (1.0f, dist * 0.005f, 24.0f) * scale;

			for (g = 0; g <= QRE_CUSTOM_GLYPH_SEGS; g++)
			{
				const float a = (45.0f + 270.0f * (float)g / (float)QRE_CUSTOM_GLYPH_SEGS) * deg2rad;

				xy[g * 2 + 0] = cx + cosf (a) * radius;
				xy[g * 2 + 1] = cy - sinf (a) * radius;
			}

			QR_GUI_DrawPolyline (xy, QRE_CUSTOM_GLYPH_SEGS + 1, RT_PackColorToUint32 (200, 235, 255, 255), 2.0f);

			{
				const int ci = (int)(l->uniqueID - ((uint64_t)UINT32_MAX + 1));

				if (ci >= 0 && ci < custom_count && custom[ci].spot &&
				    (custom[ci].dir[0] != 0.0f || custom[ci].dir[1] != 0.0f || custom[ci].dir[2] != 0.0f))
				{
					QRE_DrawSpotCone (l->position, custom[ci].dir, custom[ci].angle_outer,
					                  RT_PackColorToUint32 (255, 214, 64, 255));
					QRE_DrawSpotCone (l->position, custom[ci].dir, custom[ci].angle_inner,
					                  RT_PackColorToUint32 (255, 255, 255, 255));
				}
			}
		}
	}

	QRE_DrawGizmoArrows ();
}

// Opens one texture's material group in the panel: the pick path and the
// Entities tab both end here.
static void QRE_OpenMaterial (qmodel_t *model, msurface_t *surf, entity_t *ent, gltexture_t *glt)
{
	char texname[MAX_QPATH];
	char *dot;
	int   i;

	if (!glt)
		return;
	if (!QR_GUI_Ready ())
	{
		QRE_Notify ("the ImGui panel is not available");
		return;
	}

	qre.pick_model = model;
	qre.pick_surf = surf;
	qre.pick_ent = ent;
	qre.pick_glt = glt;
	qre.hover_model = NULL;
	qre.hover_surf = NULL;
	qre.hover_ent = NULL;
	qre.hover_glt = NULL;

	RT_MAT_NormalizeName (glt->name, texname, sizeof (texname));
	dot = strrchr (texname, '.');
	if (dot && !strchr (dot, ':'))
		*dot = '\0';

	q_strlcpy (qre.pick_name, texname, sizeof (qre.pick_name));

	if (qre.mode == QRE_MODE_LIGHT)
	{
		Con_Printf ("qr light editor: picked emitter '%s'\n", texname);
	}
	else
	{
		QRE_ResolveGroup (texname);
		QRE_FramePickInit ();

		Con_Printf ("qr editor: picked '%s' (%d material(s) in the group)\n", texname, qre.group_count);
		for (i = 0; i < qre.group_count; i++)
			Con_Printf ("qr editor:   group material '%s'\n", qre.group[i]->name);
	}

	// the panel owns the mouse: free the cursor (keeping its motion events
	// for ImGui), freeze the camera
	QRE_CursorMode (true);
}

// Hover pick (crosshair, flying) or select pick (fire button).
static void QRE_DoPick (qboolean select)
{
	qmodel_t    *model;
	msurface_t  *surf;
	entity_t    *ent;
	gltexture_t *glt;

	// the light editor aims at the lights themselves, not at the surfaces
	if (qre.mode == QRE_MODE_LIGHT)
	{
		QRE_DoLightPick (select);
		return;
	}

	if (!QRE_TracePick (&model, &surf, &ent, &glt))
	{
		qre.hover_model = NULL;
		qre.hover_surf = NULL;
		qre.hover_ent = NULL;
		qre.hover_glt = NULL;
		return;
	}

	if (!select)
	{
		qre.hover_model = model;
		qre.hover_surf = surf;
		qre.hover_ent = ent;
		qre.hover_glt = glt;
		return;
	}

	qre.entity_sel_model = NULL;
	qre.entity_preview_model = NULL;

	QRE_OpenMaterial (model, surf, ent, glt);
}

// ---------------------------------------------------------------------------
// Selection outline
// ---------------------------------------------------------------------------

#define QRE_OUTLINE_MAX 256
#define QRE_NEAR_CLIP   1.0f

static qboolean QRE_ProjectClippedEdge (const vec3_t a, const vec3_t b,
                                        const vec3_t forward, const vec3_t right, const vec3_t up,
                                        float tan_x, float tan_y, float seg[4])
{
	vec3_t da, db;
	float  xa, ya, za, xb, yb, zb;

	VectorSubtract (a, r_refdef.vieworg, da);
	VectorSubtract (b, r_refdef.vieworg, db);

	za = DotProduct (da, forward);
	zb = DotProduct (db, forward);
	if (za <= QRE_NEAR_CLIP && zb <= QRE_NEAR_CLIP)
		return false;

	xa = DotProduct (da, right);
	ya = DotProduct (da, up);
	xb = DotProduct (db, right);
	yb = DotProduct (db, up);

	if (za < QRE_NEAR_CLIP)
	{
		const float t = (QRE_NEAR_CLIP - za) / (zb - za);

		xa += t * (xb - xa);
		ya += t * (yb - ya);
		za = QRE_NEAR_CLIP;
	}
	else if (zb < QRE_NEAR_CLIP)
	{
		const float t = (QRE_NEAR_CLIP - za) / (zb - za);

		xb = xa + t * (xb - xa);
		yb = ya + t * (yb - ya);
		zb = QRE_NEAR_CLIP;
	}

	seg[0] = (0.5f + 0.5f * (xa / za) / tan_x) * (float)glwidth;
	seg[1] = (0.5f - 0.5f * (ya / za) / tan_y) * (float)glheight;
	seg[2] = (0.5f + 0.5f * (xb / zb) / tan_x) * (float)glwidth;
	seg[3] = (0.5f - 0.5f * (yb / zb) / tan_y) * (float)glheight;
	return true;
}

static void QRE_EmitClippedPolygon (const vec3_t *world, int n, uint32_t color)
{
	const float deg2rad = 3.14159265f / 180.0f;
	float       xy[(QRE_OUTLINE_MAX + 1) * 2];
	qboolean    all_visible = true;
	int         i;

	if (n < 3 || n > QRE_OUTLINE_MAX || glwidth <= 0 || glheight <= 0)
		return;

	for (i = 0; i < n; i++)
	{
		if (!QRE_WorldToScreen (world[i], &xy[i * 2], &xy[i * 2 + 1]))
		{
			all_visible = false;
			break;
		}
	}

	if (all_visible)
	{
		xy[n * 2 + 0] = xy[0];
		xy[n * 2 + 1] = xy[1];
		QR_GUI_DrawPolyline (xy, n + 1, color, 2.0f);
		return;
	}

	{
		vec3_t forward, right, up;
		float  tan_y, tan_x;

		tan_y = tanf (r_fovy * deg2rad * 0.5f);
		tan_x = tan_y * ((float)glwidth / (float)glheight);
		if (tan_x <= 0.0f || tan_y <= 0.0f)
			return;

		AngleVectors (r_refdef.viewangles, forward, right, up);
		for (i = 0; i < n; i++)
		{
			float seg[4];

			if (QRE_ProjectClippedEdge (world[i], world[(i + 1) % n],
			                            forward, right, up, tan_x, tan_y, seg))
				QR_GUI_DrawPolyline (seg, 2, color, 2.0f);
		}
	}
}

static void QRE_EmitOutline (qmodel_t *model, msurface_t *surf, entity_t *ent, uint32_t color)
{
	QrTransform transform = RT_GetBrushModelMatrix (ent);
	vec3_t      verts[QRE_OUTLINE_MAX];
	vec3_t      world[QRE_OUTLINE_MAX];
	vec3_t      n_world, to_view, first;
	float       nudge = 0.35f;
	int         n = 0;
	int         i, j;

	if (surf->numedges > 0)
		n = surf->numedges;
	else if (surf->polys && surf->polys->numverts > 0)
		n = surf->polys->numverts;

	if (n < 3)
		return;
	if (n > QRE_OUTLINE_MAX)
		n = QRE_OUTLINE_MAX;

	if (surf->numedges > 0)
	{
		for (i = 0; i < n; i++)
		{
			const int e = model->surfedges[surf->firstedge + i];

			if (e >= 0)
				VectorCopy (model->vertexes[model->edges[e].v[0]].position, verts[i]);
			else
				VectorCopy (model->vertexes[model->edges[-e].v[1]].position, verts[i]);
		}
	}
	else
	{
		glpoly_t *p = surf->polys;

		for (i = 0; i < n; i++)
			VectorCopy (p->verts[i], verts[i]);
	}

	for (j = 0; j < 3; j++)
		n_world[j] = transform.matrix[j][0] * surf->plane->normal[0]
		           + transform.matrix[j][1] * surf->plane->normal[1]
		           + transform.matrix[j][2] * surf->plane->normal[2];

	for (j = 0; j < 3; j++)
		first[j] = transform.matrix[j][0] * verts[0][0]
		         + transform.matrix[j][1] * verts[0][1]
		         + transform.matrix[j][2] * verts[0][2]
		         + transform.matrix[j][3];
	VectorSubtract (r_origin, first, to_view);
	if (DotProduct (to_view, n_world) < 0.0f)
		nudge = -nudge;

	for (i = 0; i < n; i++)
	{
		for (j = 0; j < 3; j++)
			world[i][j] = transform.matrix[j][0] * verts[i][0]
			            + transform.matrix[j][1] * verts[i][1]
			            + transform.matrix[j][2] * verts[i][2]
			            + transform.matrix[j][3]
			            + nudge * n_world[j];
	}

	QRE_EmitClippedPolygon (world, n, color);
}

static void QRE_EmitBoxOutline (entity_t *ent, uint32_t color)
{
	static const int edges[12][2] = {
		{ 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 },
		{ 4, 5 }, { 5, 7 }, { 7, 6 }, { 6, 4 },
		{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
	};
	float       m[16];
	QrTransform transform;
	vec3_t      mins, maxs;
	int         i, j;

	if (!ent || !ent->model)
		return;

	if (ent->model->type == mod_sprite)
	{
		mspriteframe_t *frame = R_GetSpriteFrame (ent);
		vec3_t          quad[4];

		if (!frame)
			return;

		R_GetSpriteQuadCorners (ent, frame, quad);
		QRE_EmitClippedPolygon (quad, 4, color);
		return;
	}

	VectorCopy (ent->model->mins, mins);
	VectorCopy (ent->model->maxs, maxs);
	if (mins[0] == maxs[0] && mins[1] == maxs[1] && mins[2] == maxs[2])
	{
		mins[0] = mins[1] = mins[2] = -16.0f;
		maxs[0] = maxs[1] = maxs[2] = 16.0f;
	}

	IdentityMatrix (m);
	R_RotateForEntity (m, ent->origin, ent->angles);
	transform = RT_GetModelTransform (m);

	{
		const float deg2rad = 3.14159265f / 180.0f;
		vec3_t      box[8];
		vec3_t      forward, right, up;
		float       tan_y, tan_x;

		if (glwidth <= 0 || glheight <= 0)
			return;
		tan_y = tanf (r_fovy * deg2rad * 0.5f);
		tan_x = tan_y * ((float)glwidth / (float)glheight);
		if (tan_x <= 0.0f || tan_y <= 0.0f)
			return;
		AngleVectors (r_refdef.viewangles, forward, right, up);

		for (i = 0; i < 8; i++)
		{
			vec3_t local;

			local[0] = (i & 1) ? maxs[0] : mins[0];
			local[1] = (i & 2) ? maxs[1] : mins[1];
			local[2] = (i & 4) ? maxs[2] : mins[2];

			for (j = 0; j < 3; j++)
			{
				box[i][j] = transform.matrix[j][0] * local[0]
				          + transform.matrix[j][1] * local[1]
				          + transform.matrix[j][2] * local[2]
				          + transform.matrix[j][3];
			}
		}

		for (i = 0; i < 12; i++)
		{
			float seg[4];

			if (QRE_ProjectClippedEdge (box[edges[i][0]], box[edges[i][1]],
			                            forward, right, up, tan_x, tan_y, seg))
				QR_GUI_DrawPolyline (seg, 2, color, 2.0f);
		}
	}
}

static void QRE_DrawOverlay (void)
{
	if (qre.mode == QRE_MODE_LIGHT)
	{
		QRE_DrawLightWireframes ();
		return;
	}

	if (qre.panel_open && (qre.pick_surf || (qre.pick_ent && qre.pick_glt)))
	{
		const uint32_t color = RT_PackColorToUint32 (255, 255, 255, 255);

		if (qre.pick_surf)
			QRE_EmitOutline (qre.pick_model, qre.pick_surf, qre.pick_ent, color);
		else
			QRE_EmitBoxOutline (qre.pick_ent, color);
	}
	else if (!qre.panel_open && qre.hover_surf)
	{
		QRE_EmitOutline (qre.hover_model, qre.hover_surf, qre.hover_ent, RT_PackColorToUint32 (255, 214, 64, 255));
	}
	else if (!qre.panel_open && qre.hover_surf == NULL && qre.hover_ent && qre.hover_glt)
	{
		QRE_EmitBoxOutline (qre.hover_ent, RT_PackColorToUint32 (255, 214, 64, 255));
	}
}

// ---------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------

static void QRE_MoveCamera (void)
{
	vec3_t fwd, right, up;
	float  fm, sm, um, speed;
	int    i;

	AngleVectors (cl.viewangles, fwd, right, up);

	fm = (float)((in_forward.state & 1) - (in_back.state & 1));
	sm = (float)((in_moveright.state & 1) - (in_moveleft.state & 1));
	um = (float)(((in_up.state | in_jump.state) & 1) - (in_down.state & 1));

	speed = 450.0f * (float)host_frametime;
	if (keydown[K_SHIFT])
		speed *= 3.0f;

	for (i = 0; i < 3; i++)
		qre.cam_origin[i] += (fwd[i] * fm + right[i] * sm + up[i] * um) * speed;
}

void QR_Editor_UpdateView (void)
{
	if (!qre.active)
		return;

	if (QR_Editor_Flying ())
		QRE_MoveCamera ();

	VectorCopy (qre.cam_origin, r_refdef.vieworg);
	VectorCopy (cl.viewangles, r_refdef.viewangles);

	if (QR_Editor_ShowViewModel ())
	{
		cl.viewent.model = qre.entity_preview_model;
		cl.viewent.frame = qre.entity_frame;
		cl.viewent.lerpflags |= LERP_RESETANIM;
		VectorCopy (cl.viewangles, cl.viewent.angles);
		VectorCopy (r_refdef.vieworg, cl.viewent.origin);
	}

	// the frame slider drives the picked entity's frame: the world shows the
	// frame the panel edits, and the entity's own value comes back as soon as
	// the panel stops showing its group
	if (qre.mode == QRE_MODE_MATERIAL && qre.mat_tab == 0 && qre.frame_tex >= 0 &&
	    QRE_EntityValid (qre.pick_ent) && qre.pick_ent->model == qre.pick_model &&
	    (QRE_FrameGroup () || QRE_BrushFrames ()))
		QRE_FrameOverrideApply ();
	else
		QRE_FrameOverrideRelease (true);

	// the dirty materials are flushed by QR_Editor_FlushDirty on the host path
	// before R_MarkSurfaces reads the static-submit flag (SCR_UpdateScreen):
	// this task runs after that read, so a re-submit from here is a frame late
}

// ---------------------------------------------------------------------------
// Panel (Dear ImGui)
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Texture preview (the emissive color picker)
// ---------------------------------------------------------------------------

static void QRE_FreePreview (void)
{
	int i;

	qre_actions.preview_req_count = 0;

	for (i = 0; i < QRE_PREVIEW_SLOTS; i++)
	{
		qre_preview_t *slot = &qre.preview[i];

		if (slot->mat != QR_NO_MATERIAL)
			qrDestroyMaterial (vulkan_globals.instance, slot->mat);
		if (slot->pixels)
			Mem_Free (slot->pixels);
		memset (slot, 0, sizeof (*slot));
	}
}

// The pixels the emissive mask is synthesized from: the author's texture_base
// when the material has one, the engine texture of the picked face otherwise.
// The eyedropper samples this copy, so a picked color is the color the
// synthesis will match, and the same pixels become the preview's QrMaterial.
// A slot stays alive while the frame still draws it; a failed load is cached
// too, so a texture that cannot be read is not decoded once per frame.
// The engine texture of one texture frame of the picked model or sprite: what
// the preview must show for that frame, whatever texture was picked. A frame
// the model does not have (or a pick that is not a model) answers NULL.
static gltexture_t *QRE_FrameTexture (int frame)
{
	if (!qre.pick_model || frame < 0)
		return NULL;

	if (qre.pick_model->type == mod_alias)
	{
		aliashdr_t *hdr = (aliashdr_t *)Mod_Extradata (qre.pick_model);

		if (!hdr || frame >= hdr->numskins)
			return NULL;

		return hdr->gltextures[frame][0];
	}

	if (qre.pick_model->type == mod_sprite)
	{
		msprite_t     *psprite = (msprite_t *)qre.pick_model->extradata;
		mspriteframe_t *f;

		if (!psprite || frame >= psprite->numframes)
			return NULL;

		if (psprite->frames[frame].type != SPR_SINGLE)
		{
			// a group animates through its own steps: its first frame stands in
			mspritegroup_t *group = (mspritegroup_t *)psprite->frames[frame].frameptr;

			if (!group || group->numframes <= 0)
				return NULL;

			f = group->frames[0];
		}
		else
		{
			f = psprite->frames[frame].frameptr;
		}

		return f ? f->gltexture : NULL;
	}

	return NULL;
}

static qre_preview_t *QRE_PreviewLoadMain (const char *key, const char *mat_name,
                                           const char *filename_base, gltexture_t *pick_glt,
                                           gltexture_t *frame_tex)
{
	qre_preview_t *slot;
	byte          *pixels = NULL;
	int            i, victim = -1;
	int            w = 0, h = 0;

	for (i = 0; i < QRE_PREVIEW_SLOTS; i++)
	{
		if (!strcmp (key, qre.preview[i].key))
		{
			qre.preview[i].last_frame = (unsigned)host_framecount;
			return (qre.preview[i].mat != QR_NO_MATERIAL) ? &qre.preview[i] : NULL;
		}
	}

	// an empty slot first, or the least recently used one this frame has not drawn
	for (i = 0; i < QRE_PREVIEW_SLOTS; i++)
	{
		if (!qre.preview[i].key[0])
		{
			victim = i;
			break;
		}
		if (qre.preview[i].last_frame == (unsigned)host_framecount)
			continue;
		if (victim < 0 || qre.preview[i].last_frame < qre.preview[victim].last_frame)
			victim = i;
	}
	if (victim < 0)
		return NULL;

	slot = &qre.preview[victim];

	if (slot->mat != QR_NO_MATERIAL)
	{
		qrDestroyMaterial (vulkan_globals.instance, slot->mat);
		slot->mat = QR_NO_MATERIAL;
	}
	if (slot->pixels)
	{
		Mem_Free (slot->pixels);
		slot->pixels = NULL;
	}
	slot->w = slot->h = 0;
	q_strlcpy (slot->key, key, sizeof (slot->key));
	slot->last_frame = (unsigned)host_framecount;

	if (filename_base && filename_base[0])
	{
		rt_material_t *live_mat = RT_MAT_Find (mat_name);
		gltexture_t   *override_tex;

		if (live_mat && !strcmp (live_mat->filename_base, filename_base))
			pixels = RT_MAT_LoadTexture (live_mat, RT_MAT_TEX_BASE, &w, &h);
		if (!pixels)
		{
			override_tex = TexMgr_FindTextureByNormalizedName (filename_base);
			if (override_tex)
				pixels = TexMgr_LoadRgbaForPreview (override_tex, &w, &h);
		}
		if (!pixels)
			pixels = QRE_TextureBrowserResolve (filename_base, &w, &h);
	}
	else
	{
		// the texture of the frame the material stands for: a model's skin or a
		// sprite's frame; otherwise resolve the material's own engine texture
		// before falling back to pick_glt so animated brush frames show their
		// own frame rather than frame 0.
		gltexture_t *tex = frame_tex;

		if (!tex)
			tex = TexMgr_FindTextureByNormalizedName (mat_name);
		if (!tex)
			tex = pick_glt;

		pixels = TexMgr_LoadRgbaForPreview (tex, &w, &h);
	}

	if (!pixels || w <= 0 || h <= 0)
	{
		if (pixels)
			Mem_Free (pixels);
		return NULL;
	}

	{
		QrMaterialCreateInfo info;

		memset (&info, 0, sizeof (info));
		info.size.width = (uint32_t)w;
		info.size.height = (uint32_t)h;
		info.textures.pDataAlbedoAlpha = pixels;
		// nearest: the preview is the author's pixels, not a resampled picture
		// of them, so a mask's edges and a zoomed texel stay crisp
		info.filter = QR_SAMPLER_FILTER_NEAREST;
		info.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

		if (qrCreateMaterial (vulkan_globals.instance, &info, &slot->mat) != QR_SUCCESS)
		{
			slot->mat = QR_NO_MATERIAL;
			Mem_Free (pixels);
			return NULL;
		}
	}

	slot->pixels = pixels;
	slot->w = w;
	slot->h = h;
	return slot;
}

static void QRE_PreviewPump (void)
{
	int i;

	for (i = 0; i < qre_actions.preview_req_count; i++)
	{
		const qre_preview_req_t *req = &qre_actions.preview_reqs[i];

		QRE_PreviewLoadMain (req->key, req->mat_name, req->filename_base,
		                     req->pick_glt, req->frame_tex);
	}
	qre_actions.preview_req_count = 0;
}

static qre_preview_t *QRE_PreviewFor (rt_material_t *m)
{
	char         key[MAX_QPATH * 2 + 32];
	gltexture_t *frame_tex;
	int          i;

	q_snprintf (key, sizeof (key), "%s|%s|%p", m->name, m->filename_base, (void *)qre.pick_glt);

	for (i = 0; i < QRE_PREVIEW_SLOTS; i++)
	{
		if (!strcmp (key, qre.preview[i].key))
		{
			qre.preview[i].last_frame = (unsigned)host_framecount;
			return (qre.preview[i].mat != QR_NO_MATERIAL) ? &qre.preview[i] : NULL;
		}
	}

	frame_tex = m->filename_base[0] ? NULL : QRE_FrameTexture (QRE_FrameDigit (m->name));

	if (Tasks_IsWorker ())
	{
		// SCR_DrawGUI runs on a worker task: enqueue preview material
		// creation/destruction for the main thread (QRE_DrainActions) instead
		// of calling qrCreateMaterial/qrDestroyMaterial concurrently with
		// render tasks.
		for (i = 0; i < qre_actions.preview_req_count; i++)
		{
			if (!strcmp (qre_actions.preview_reqs[i].key, key))
				return NULL;
		}
		if (qre_actions.preview_req_count < QRE_PREVIEW_SLOTS)
		{
			qre_preview_req_t *req = &qre_actions.preview_reqs[qre_actions.preview_req_count++];

			q_strlcpy (req->key, key, sizeof (req->key));
			q_strlcpy (req->mat_name, m->name, sizeof (req->mat_name));
			q_strlcpy (req->filename_base, m->filename_base, sizeof (req->filename_base));
			req->pick_glt = qre.pick_glt;
			req->frame_tex = frame_tex;
		}
		return NULL;
	}

	return QRE_PreviewLoadMain (key, m->name, m->filename_base, qre.pick_glt, frame_tex);
}

// ---------------------------------------------------------------------------
// Per-parameter reset
// ---------------------------------------------------------------------------

// The state a parameter is reset to: the snapshot taken on start (retaken by
// Apply), or the defaults for a material the editor created in this session.
static const rt_material_t *QRE_OriginalOf (const rt_material_t *m, rt_material_t *defbuf)
{
	int i;

	for (i = 0; i < qre.snap_map_count; i++)
	{
		if (!strcmp (qre.snap_map[i].name, m->name))
			return &qre.snap_map[i];
	}
	for (i = 0; i < qre.snap_global_count; i++)
	{
		if (!strcmp (qre.snap_global[i].name, m->name))
			return &qre.snap_global[i];
	}

	QRE_InitDefault (defbuf, m->name);
	return defbuf;
}

static qboolean QRE_PolyUvEqual (const float a[][2], const float b[][2])
{
	for (int p = 0; p < RT_MAT_EMIS_POLY_MAX; p++)
	{
		if (a[p][0] != b[p][0] || a[p][1] != b[p][1])
			return false;
	}
	return true;
}

static qboolean QRE_SssBlockEqual (const rt_sss_block_t *a, const rt_sss_block_t *b)
{
	if (a->color[0] != b->color[0] || a->color[1] != b->color[1] || a->color[2] != b->color[2])
		return false;
	if (a->threshold != b->threshold || a->feather != b->feather || a->factor != b->factor)
		return false;
	if (a->poly_count != b->poly_count || a->has_threshold != b->has_threshold ||
	    a->has_feather != b->has_feather || a->has_factor != b->has_factor)
		return false;
	return QRE_PolyUvEqual (a->poly_uv, b->poly_uv);
}

static qboolean QRE_EmissiveBlockEqual (const rt_emissive_t *a, const rt_emissive_t *b)
{
	if (a->color[0] != b->color[0] || a->color[1] != b->color[1] || a->color[2] != b->color[2])
		return false;
	if (a->threshold != b->threshold || a->feather != b->feather ||
	    a->factor != b->factor || a->blend != b->blend)
		return false;
	if (a->poly_count != b->poly_count || a->has_threshold != b->has_threshold ||
	    a->has_feather != b->has_feather || a->has_factor != b->has_factor ||
	    a->has_blend != b->has_blend)
		return false;
	return QRE_PolyUvEqual (a->poly_uv, b->poly_uv);
}

static qboolean QRE_IsSssBlocksChanged (const rt_material_t *m, const rt_material_t *orig)
{
	if (m->has_sss_blocks != orig->has_sss_blocks ||
	    m->sss_block_count != orig->sss_block_count)
		return true;

	for (int i = 0; i < m->sss_block_count; i++)
	{
		if (!QRE_SssBlockEqual (&m->sss_blocks[i], &orig->sss_blocks[i]))
			return true;
	}
	return false;
}

static qboolean QRE_IsEmissiveBlocksChanged (const rt_material_t *m, const rt_material_t *orig)
{
	// every block's color and tone controls count as one parameter, and the
	// editor's own name for a block is not one of them; the slots past the
	// last block are not part of the list
	if (m->has_color_emissive != orig->has_color_emissive ||
	    m->color_emissive_count != orig->color_emissive_count)
		return true;

	for (int i = 0; i < m->color_emissive_count; i++)
	{
		if (!QRE_EmissiveBlockEqual (&m->color_emissive[i], &orig->color_emissive[i]))
			return true;
	}
	return false;
}

static qboolean QRE_ParamChanged (const rt_material_t *m, const rt_material_t *orig, int p)
{
	// the metalness checkbox is the factor's "authored" flag: it is a change
	// by itself, even when the value happens to match
	if (p == PARAM_METAL)
		return m->has_metalness_factor != orig->has_metalness_factor ||
		       m->metalness_factor != orig->metalness_factor;

	// the roughness slider authors its own override flag, so a drag that lands
	// back on the original value is still a change: the flag is what the writer
	// and the synthesis read
	if (p == PARAM_ROUGH)
		return m->has_roughness_override != orig->has_roughness_override ||
		       m->roughness_override != orig->roughness_override;

	// the focus and its soft edge display the engine's own defaults while they
	// are unauthored, so only a value that is authored on one side counts as a
	// change (a projector toggle then does not make the rows look edited)
	if (p == PARAM_EFOCUS)
		return (m->emissive_focus > 0.0f || orig->emissive_focus > 0.0f) &&
		       m->emissive_focus != orig->emissive_focus;

	if (p == PARAM_ESOFT)
		return (m->emissive_focus_soft >= 0.0f || orig->emissive_focus_soft >= 0.0f) &&
		       m->emissive_focus_soft != orig->emissive_focus_soft;

	if (p == PARAM_CEMIS)
		return QRE_IsEmissiveBlocksChanged (m, orig);

	if (p == PARAM_CSSS)
		return QRE_IsSssBlocksChanged (m, orig);

	switch (qre_params[p].type)
	{
	case QRE_T_FLOAT:  return QRE_GetFloat (m, p) != QRE_GetFloat (orig, p);
	case QRE_T_INT:
	case QRE_T_COMBO:  return QRE_GetInt (m, p) != QRE_GetInt (orig, p);
	case QRE_T_BOOL:   return QRE_GetBool (m, p) != QRE_GetBool (orig, p);
	case QRE_T_TEXT:   return strcmp (QRE_GetText (m, p), QRE_GetText (orig, p)) != 0;
	case QRE_T_COLOR:
	{
		qboolean e1, e2;
		float    c1[3], c2[3];

		QRE_GetColor (m, p, &e1, c1);
		QRE_GetColor (orig, p, &e2, c2);
		return e1 != e2 || c1[0] != c2[0] || c1[1] != c2[1] || c1[2] != c2[2];
	}
	default:
		return false;
	}
}

static qboolean QRE_ResetBlockParam (int g, int p, const rt_material_t *orig)
{
	rt_material_t *m;

	if (p == PARAM_CEMIS)
	{
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->has_color_emissive = orig->has_color_emissive;
		m->color_emissive_count = orig->color_emissive_count;
		m->emissive_blend = orig->emissive_blend;
		for (int i = 0; i < RT_MAT_MAX_EMISSIVE_COLORS; i++)
			m->color_emissive[i] = orig->color_emissive[i];
		QRE_MarkDirtyFull (m);
		return true;
	}
	if (p == PARAM_SSS_STRENGTH && !orig->has_sss_strength)
	{
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->has_sss_strength = false;
		m->sss_strength = orig->sss_strength;
		QRE_MarkDirtyFull (m);
		return true;
	}
	if (p == PARAM_CSSS)
	{
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->has_sss_blocks = orig->has_sss_blocks;
		m->sss_block_count = orig->sss_block_count;
		for (int i = 0; i < RT_MAT_MAX_SSS_BLOCKS; i++)
			m->sss_blocks[i] = orig->sss_blocks[i];
		QRE_MarkDirtyFull (m);
		return true;
	}
	return false;
}

static void QRE_ResetParam (int g, int p, const rt_material_t *orig)
{
	rt_material_t *m;

	if (QRE_ResetBlockParam (g, p, orig))
		return;

	if (p == PARAM_METAL && !orig->has_metalness_factor)
	{
		// QRE_SetFloat would author the factor; the original never had one
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->has_metalness_factor = false;
		m->metalness_factor = orig->metalness_factor;
		QRE_MarkDirty (m);
		return;
	}

	if (p == PARAM_ROUGH && !orig->has_roughness_override)
	{
		// QRE_SetFloat would author the override; the original never had one
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->has_roughness_override = false;
		m->roughness_override = orig->roughness_override;
		QRE_MarkDirty (m);
		return;
	}

	if (p == PARAM_ROUGH && orig->has_roughness_override && !(orig->roughness_override > 0.0f))
	{
		// the original pins the roughness at 0, which QRE_SetFloat cannot
		// author (0 clears the override there): restore the flag directly
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->has_roughness_override = true;
		m->roughness_override = 0.0f;
		QRE_MarkDirty (m);
		return;
	}

	if (p == PARAM_EFOCUS && !(orig->emissive_focus > 0.0f))
	{
		// the original had no cone: put the unauthored state back instead of
		// authoring the default the slider displays
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->emissive_focus = -1.0f;
		QRE_MarkDirtyLight (m);
		return;
	}

	if (p == PARAM_ESOFT && orig->emissive_focus_soft < 0.0f)
	{
		// likewise: the engine derives this one from the focus angle
		QRE_EnsureLive (g);
		m = qre.group[g];
		m->emissive_focus_soft = -1.0f;
		QRE_MarkDirtyLight (m);
		return;
	}

	if (p == PARAM_MIRROR)
	{
		// mirror forces roughness_override to 0 while it is on; un-mirroring
		// brings the original override back with it
		QRE_SetBool (g, p, QRE_GetBool (orig, p));
		if (!QRE_GetBool (orig, p))
		{
			QRE_SetFloat (g, PARAM_ROUGH, QRE_GetFloat (orig, PARAM_ROUGH));
			QRE_EnsureLive (g);
			qre.group[g]->has_roughness_override = orig->has_roughness_override;
		}
		return;
	}

	switch (qre_params[p].type)
	{
	case QRE_T_FLOAT:
		QRE_SetFloat (g, p, QRE_GetFloat (orig, p));
		break;
	case QRE_T_INT:
	case QRE_T_COMBO:
		QRE_SetInt (g, p, QRE_GetInt (orig, p));
		break;
	case QRE_T_BOOL:
		QRE_SetBool (g, p, QRE_GetBool (orig, p));
		break;
	case QRE_T_TEXT:
		QRE_SetTextDirect (g, p, QRE_GetText (orig, p));
		break;
	case QRE_T_COLOR:
	{
		qboolean enabled;
		float    rgb[3];
		int      c;

		// the channels are restored even behind a disabled color: enabling it
		// again has to show the original tint, not the last one edited
		QRE_GetColor (orig, p, &enabled, rgb);
		for (c = 0; c < 3; c++)
			QRE_SetColorChannel (g, p, c, rgb[c]);
		QRE_SetColorEnabled (g, p, enabled);
		break;
	}
	default:
		break;
	}
}

// Gives a block the lowest free name of its kind ("Color 3", "Mask 1"); the
// name stays with the block when the array is compacted, so a removal does not
// renumber the blocks after it.
static void QRE_EmissiveSetName (rt_material_t *m, rt_emissive_t *block)
{
	int n = 0;

	for (;;)
	{
		char     probe[32];
		qboolean used = false;
		int      i;

		n++;
		q_snprintf (probe, sizeof (probe), (block->poly_count >= 3) ? "Mask %d" : "Color %d", n);

		for (i = 0; i < m->color_emissive_count; i++)
		{
			if (&m->color_emissive[i] != block && !strcmp (m->color_emissive[i].name, probe))
			{
				used = true;
				break;
			}
		}

		if (!used)
		{
			q_strlcpy (block->name, probe, sizeof (block->name));
			return;
		}
	}
}

static int QRE_EmissiveNameNumber (const char *name)
{
	const char *p = strrchr (name, ' ');

	return (p != NULL) ? atoi (p + 1) : 0;
}

static qboolean QRE_EmissiveBefore (const rt_material_t *m, int a, int b)
{
	const rt_emissive_t *ba = &m->color_emissive[a];
	const rt_emissive_t *bb = &m->color_emissive[b];
	const qboolean       mask_a = (ba->poly_count >= 3) ? true : false;
	const qboolean       mask_b = (bb->poly_count >= 3) ? true : false;

	if (mask_a != mask_b)
		return mask_a ? false : true;

	return QRE_EmissiveNameNumber (ba->name) < QRE_EmissiveNameNumber (bb->name);
}

// The Emissive section of a material: one list of its luma blocks, the form of
// the chosen one (the eyedropper for a color, the polygon editor for a mask)
// and the buttons that add a block.
static void QRE_EmissiveEditor (int g)
{
	rt_material_t *m = qre.group[g];
	int            ci;

	for (ci = 0; ci < m->color_emissive_count; ci++)
	{
		if (m->color_emissive[ci].name[0] == '\0')
			QRE_EmissiveSetName (m, &m->color_emissive[ci]);
	}

	{
		char        labels[RT_MAT_MAX_EMISSIVE_COLORS][32];
		const char *items[RT_MAT_MAX_EMISSIVE_COLORS];
		int         order[RT_MAT_MAX_EMISSIVE_COLORS];
		int         count = 0, i, sel;

		for (ci = 0; ci < m->color_emissive_count; ci++)
			order[count++] = ci;

		for (i = 0; i < count; i++)
		{
			int j;

			for (j = i + 1; j < count; j++)
			{
				if (QRE_EmissiveBefore (m, order[j], order[i]))
				{
					const int t = order[i];

					order[i] = order[j];
					order[j] = t;
				}
			}
		}

		if (count > 0)
		{
			for (i = 0; i < count; i++)
			{
				q_strlcpy (labels[i], m->color_emissive[order[i]].name, sizeof (labels[i]));
				items[i] = labels[i];
			}

			sel = 0;

			for (i = 0; i < count; i++)
			{
				if (order[i] == qre.luma_sel[g])
					sel = i;
			}
			qre.luma_sel[g] = order[sel];

			if (m->color_emissive[qre.luma_sel[g]].poly_count >= 3)
			{
				QR_GUI_LabelDim ("the mask below: drag a point, an edge to slide it, Shift+drag an edge");
				QR_GUI_LabelDim ("along its own normal; Ctrl+click adds a point; Ctrl+wheel zooms");
			}
			else
			{
				QR_GUI_LabelDim ("the preview below: click a pixel to set the color; Ctrl+wheel zooms");
			}
			QR_GUI_Spacing ();

			if (QR_GUI_ComboFiltered ("colors & masks", &sel, items, count,
			                          "The luma block the form below edits."))
				qre.luma_sel[g] = order[sel];

			QR_GUI_Spacing ();
		}
	}

	for (ci = 0; ci < m->color_emissive_count; ci++)
	{
		char     id[32];
		char     label[32];
		qboolean open;
		qboolean poly;

		q_snprintf (id, sizeof (id), "cemis%d", ci);
		poly = (m->color_emissive[ci].poly_count >= 3) ? true : false;
		q_strlcpy (label, m->color_emissive[ci].name, sizeof (label));

		QR_GUI_PushID (id);
		open = (qre.luma_sel[g] == ci) ? true : false;

		if (open)
		{
			const qboolean can_paste = (qre.luma_clip_valid &&
			                            ((qre.luma_clip.poly_count >= 3) == poly)) ? true : false;
			int            actions;

			actions = QR_GUI_BlockActions (label, can_paste,
			                               "Copy this block's settings to paste into another block of the same kind.",
			                               "Paste the copied settings into this block.",
			                               "Remove this color or mask block");

			if (actions & 1)
			{
				qre.luma_clip = m->color_emissive[ci];
				qre.luma_clip_valid = true;
			}
			if (actions & 2)
			{
				char keep[sizeof (m->color_emissive[ci].name)];

				QRE_EnsureLive (g);
				m = qre.group[g];

				q_strlcpy (keep, m->color_emissive[ci].name, sizeof (keep));
				m->color_emissive[ci] = qre.luma_clip;
				q_strlcpy (m->color_emissive[ci].name, keep, sizeof (keep));
				QRE_MarkDirtyFull (m);
			}
			if (actions & 4)
			{
				int k;

				for (k = ci; k + 1 < m->color_emissive_count; k++)
					m->color_emissive[k] = m->color_emissive[k + 1];
				m->color_emissive_count--;
				if (qre.luma_sel[g] > ci)
					qre.luma_sel[g]--;
				if (qre.luma_sel[g] >= m->color_emissive_count)
					qre.luma_sel[g] = m->color_emissive_count - 1;
				if (m->color_emissive_count == 0)
					m->has_color_emissive = false;
				QRE_MarkDirtyFull (m);
				QR_GUI_PopID ();
				break;
			}

			if (poly)
			{

				// this block's own preview: the polygon editor draws and edits
				// the mask over the texture
				{
					qre_preview_t *slot = QRE_PreviewFor (m);

					if (slot)
					{
						float poly_uv[RT_MAT_EMIS_POLY_MAX][2];
						int   poly_count = m->color_emissive[ci].poly_count;

						memcpy (poly_uv, m->color_emissive[ci].poly_uv, sizeof (poly_uv));

						if (QR_GUI_PolygonEdit ("##mask_pick", (int64_t)slot->mat, slot->w, slot->h,
						                        poly_uv, &poly_count, RT_MAT_EMIS_POLY_MAX))
						{
							QRE_EnsureLive (g);
							m = qre.group[g];
							memcpy (m->color_emissive[ci].poly_uv, poly_uv, sizeof (poly_uv));
							m->color_emissive[ci].poly_count = poly_count;
							QRE_MarkDirtyFull (m);
						}
					}
				}
			}
			else
			{
				const int res = QR_GUI_ColorRow ("##color", m->color_emissive[ci].color,
				                                 "The color this block matches, up to the threshold's distance.");

				if (res & 1)
					QRE_MarkDirtyFull (m);

				// this block's own preview: the eyedropper picks a color into it
				{
					qre_preview_t *slot = QRE_PreviewFor (m);

					if (slot)
					{
						float u = 0.5f, v = 0.5f;

						if (QR_GUI_ImagePick ("##color_pick", (int64_t)slot->mat, slot->w, slot->h, &u, &v))
						{
							const int   px = CLAMP (0, (int)(u * (float)slot->w), slot->w - 1);
							const int   py = CLAMP (0, (int)(v * (float)slot->h), slot->h - 1);
							const byte *pix = slot->pixels + ((size_t)py * (size_t)slot->w + (size_t)px) * 4;

							QRE_EnsureLive (g);
							m = qre.group[g];
							m->color_emissive[ci].color[0] = pix[0] / 255.0f;
							m->color_emissive[ci].color[1] = pix[1] / 255.0f;
							m->color_emissive[ci].color[2] = pix[2] / 255.0f;
							QRE_MarkDirtyFull (m);
						}
					}
				}

				if (QR_GUI_SliderFloat ("luma_threshold", &m->color_emissive[ci].threshold, 0.0f, 1.0f,
				                        "How far a pixel's color may differ from this block's color and still glow."))
					QRE_MarkDirtyFull (m);
			}
			{
				int feather = (int)(m->color_emissive[ci].feather + 0.5f);

				if (QR_GUI_SliderInt ("luma_feather", &feather, 0, 128,
				                      "Softens this block's mask edge over this many pixels, extending it outward without dimming the pixels it selected."))
				{
					m->color_emissive[ci].feather = (float)feather;
					QRE_MarkDirtyFull (m);
				}
			}
			if (QR_GUI_SliderFloat ("emissive_factor", &m->color_emissive[ci].factor, 0.0f, 5.0f,
			                        "Scales this block's emission: below 1 it dims, above 1 it brightens."))
				QRE_MarkDirtyFull (m);
			{
				int idx = m->color_emissive[ci].blend + 1;

				if (QR_GUI_Combo ("luma_blend", &idx, qre_emissive_blends, (int)countof (qre_emissive_blends),
				                  "How this block's glow is composited into the frame (normal, screen, overlay...)."))
				{
					m->color_emissive[ci].blend = idx - 1;
					QRE_MarkDirtyFull (m);
				}
			}
		}

		QR_GUI_PopID ();
	}

	if (m->color_emissive_count < RT_MAT_MAX_EMISSIVE_COLORS)
	{
		if (QR_GUI_Button ("Add color"))
		{
			rt_emissive_t *block;

			QRE_EnsureLive (g);
			m = qre.group[g];
			block = &m->color_emissive[m->color_emissive_count];
			memset (block, 0, sizeof (*block));
			block->color[0] = 1.0f;
			block->threshold = (m->color_emissive_threshold > 0.0f) ? m->color_emissive_threshold : 0.02f;
			block->feather = m->color_emissive_feather;
			block->factor = m->emissive_factor;
			block->blend = m->emissive_blend;
			block->has_threshold = block->has_feather = true;
			block->has_factor = block->has_blend = true;
			m->color_emissive_count++;
			m->has_color_emissive = true;
			QRE_EmissiveSetName (m, &m->color_emissive[m->color_emissive_count - 1]);
			qre.luma_sel[g] = m->color_emissive_count - 1;
			QRE_MarkDirtyFull (m);
		}
		QR_GUI_Tooltip ("Add a color block: it glows where the texture matches its color (up to ten)");
		QR_GUI_SameLine ();
		if (QR_GUI_Button ("Add mask"))
		{
			rt_emissive_t *block;

			QRE_EnsureLive (g);
			m = qre.group[g];
			block = &m->color_emissive[m->color_emissive_count];
			memset (block, 0, sizeof (*block));
			block->color[0] = 1.0f;
			block->threshold = (m->color_emissive_threshold > 0.0f) ? m->color_emissive_threshold : 0.02f;
			block->feather = m->color_emissive_feather;
			block->factor = m->emissive_factor;
			block->blend = m->emissive_blend;
			block->has_threshold = block->has_feather = true;
			block->has_factor = block->has_blend = true;
			block->poly_count = 4;
			block->poly_uv[0][0] = 0.25f; block->poly_uv[0][1] = 0.25f;
			block->poly_uv[1][0] = 0.75f; block->poly_uv[1][1] = 0.25f;
			block->poly_uv[2][0] = 0.75f; block->poly_uv[2][1] = 0.75f;
			block->poly_uv[3][0] = 0.25f; block->poly_uv[3][1] = 0.75f;
			m->color_emissive_count++;
			m->has_color_emissive = true;
			QRE_EmissiveSetName (m, &m->color_emissive[m->color_emissive_count - 1]);
			qre.luma_sel[g] = m->color_emissive_count - 1;
			QRE_MarkDirtyFull (m);
		}
		QR_GUI_Tooltip ("Add a mask block: a white square over the texture; drag its points to shape the glow (up to ten)");
	}
}

static void QRE_SssSetName (const rt_material_t *m, rt_sss_block_t *block)
{
	int n = 0;

	for (;;)
	{
		char     probe[32];
		qboolean used = false;

		n++;
		q_snprintf (probe, sizeof (probe), (block->poly_count >= 3) ? "Mask %d" : "Color %d", n);
		for (int i = 0; i < m->sss_block_count; i++)
		{
			if (&m->sss_blocks[i] != block && !strcmp (m->sss_blocks[i].name, probe))
			{
				used = true;
				break;
			}
		}
		if (!used)
		{
			q_strlcpy (block->name, probe, sizeof (block->name));
			return;
		}
	}
}

static qboolean QRE_SssBefore (const rt_material_t *m, int a, int b)
{
	const rt_sss_block_t *ba = &m->sss_blocks[a];
	const rt_sss_block_t *bb = &m->sss_blocks[b];
	const qboolean        mask_a = (ba->poly_count >= 3) ? true : false;
	const qboolean        mask_b = (bb->poly_count >= 3) ? true : false;

	if (mask_a != mask_b)
		return mask_a ? false : true;
	return QRE_EmissiveNameNumber (ba->name) < QRE_EmissiveNameNumber (bb->name);
}

static void QRE_SssSelectBlock (int g, rt_material_t *m)
{
	char        labels[RT_MAT_MAX_SSS_BLOCKS][32];
	const char *items[RT_MAT_MAX_SSS_BLOCKS];
	int         order[RT_MAT_MAX_SSS_BLOCKS];
	int         count = 0, sel = 0;

	for (int ci = 0; ci < m->sss_block_count; ci++)
	{
		if (m->sss_blocks[ci].name[0] == '\0')
			QRE_SssSetName (m, &m->sss_blocks[ci]);
		order[count++] = ci;
	}
	if (count == 0)
		return;

	for (int i = 0; i < count; i++)
	{
		for (int j = i + 1; j < count; j++)
		{
			if (QRE_SssBefore (m, order[j], order[i]))
			{
				const int t = order[i];
				order[i] = order[j];
				order[j] = t;
			}
		}
	}

	for (int i = 0; i < count; i++)
	{
		q_strlcpy (labels[i], m->sss_blocks[order[i]].name, sizeof (labels[i]));
		items[i] = labels[i];
		if (order[i] == qre.sss_sel[g])
			sel = i;
	}
	qre.sss_sel[g] = order[sel];

	if (m->sss_blocks[qre.sss_sel[g]].poly_count >= 3)
	{
		QR_GUI_LabelDim ("the mask below: drag a point, an edge to slide it, Shift+drag an edge");
		QR_GUI_LabelDim ("along its own normal; Ctrl+click adds a point; Ctrl+wheel zooms");
	}
	else
	{
		QR_GUI_LabelDim ("the preview below: click a pixel to set the color; Ctrl+wheel zooms");
	}
	QR_GUI_Spacing ();
	if (QR_GUI_ComboFiltered ("sss colors & masks", &sel, items, count,
	                          "The SSS block the form below edits."))
		qre.sss_sel[g] = order[sel];
	QR_GUI_Spacing ();
}

static void QRE_SssEditPolyBlock (int g, int ci, rt_material_t *m)
{
	qre_preview_t *slot = QRE_PreviewFor (m);
	float          poly_uv[RT_MAT_EMIS_POLY_MAX][2];
	int            poly_count = m->sss_blocks[ci].poly_count;

	if (!slot)
		return;
	for (int p = 0; p < RT_MAT_EMIS_POLY_MAX; p++)
	{
		poly_uv[p][0] = m->sss_blocks[ci].poly_uv[p][0];
		poly_uv[p][1] = m->sss_blocks[ci].poly_uv[p][1];
	}
	if (QR_GUI_PolygonEdit ("##sss_mask_pick", (int64_t)slot->mat, slot->w, slot->h,
	                        poly_uv, &poly_count, RT_MAT_EMIS_POLY_MAX))
	{
		QRE_EnsureLive (g);
		m = qre.group[g];
		for (int p = 0; p < RT_MAT_EMIS_POLY_MAX; p++)
		{
			m->sss_blocks[ci].poly_uv[p][0] = poly_uv[p][0];
			m->sss_blocks[ci].poly_uv[p][1] = poly_uv[p][1];
		}
		m->sss_blocks[ci].poly_count = poly_count;
		QRE_MarkDirtyFull (m);
	}
}

static void QRE_SssEditColorBlock (int g, int ci, rt_material_t *m)
{
	if (QR_GUI_ColorRow ("##sss_bcolor", m->sss_blocks[ci].color,
	                     "The albedo color this block matches, up to threshold.") & 1)
		QRE_MarkDirtyFull (m);

	{
		qre_preview_t *slot = QRE_PreviewFor (m);
		float          u = 0.5f, v = 0.5f;

		if (slot && QR_GUI_ImagePick ("##sss_color_pick", (int64_t)slot->mat, slot->w, slot->h, &u, &v))
		{
			const int   px = CLAMP (0, (int)(u * (float)slot->w), slot->w - 1);
			const int   py = CLAMP (0, (int)(v * (float)slot->h), slot->h - 1);
			const byte *pix = slot->pixels + ((size_t)py * (size_t)slot->w + (size_t)px) * 4;

			QRE_EnsureLive (g);
			m = qre.group[g];
			m->sss_blocks[ci].color[0] = pix[0] / 255.0f;
			m->sss_blocks[ci].color[1] = pix[1] / 255.0f;
			m->sss_blocks[ci].color[2] = pix[2] / 255.0f;
			QRE_MarkDirtyFull (m);
		}
	}

	if (QR_GUI_SliderFloat ("sss_threshold", &m->sss_blocks[ci].threshold, 0.0f, 1.0f,
	                        "How far a pixel's color may differ from this block's color and still scatter."))
		QRE_MarkDirtyFull (m);
}

static qboolean QRE_SssDrawBlock (int g, int ci)
{
	rt_material_t *m = qre.group[g];
	const qboolean poly = (m->sss_blocks[ci].poly_count >= 3) ? true : false;
	const qboolean can_paste = (qre.sss_clip_valid &&
	                            ((qre.sss_clip.poly_count >= 3) == poly)) ? true : false;
	int actions;

	actions = QR_GUI_BlockActions (m->sss_blocks[ci].name, can_paste,
	                               "Copy this SSS block's settings.",
	                               "Paste the copied settings into this SSS block.",
	                               "Remove this SSS color or mask block");
	if (actions & 1)
	{
		qre.sss_clip = m->sss_blocks[ci];
		qre.sss_clip_valid = true;
	}
	if (actions & 2)
	{
		char keep[sizeof (m->sss_blocks[ci].name)];

		QRE_EnsureLive (g);
		m = qre.group[g];
		q_strlcpy (keep, m->sss_blocks[ci].name, sizeof (keep));
		m->sss_blocks[ci] = qre.sss_clip;
		q_strlcpy (m->sss_blocks[ci].name, keep, sizeof (keep));
		QRE_MarkDirtyFull (m);
	}
	if (actions & 4)
	{
		for (int k = ci; k + 1 < m->sss_block_count; k++)
			m->sss_blocks[k] = m->sss_blocks[k + 1];
		m->sss_block_count--;
		if (qre.sss_sel[g] > ci)
			qre.sss_sel[g]--;
		if (qre.sss_sel[g] >= m->sss_block_count)
			qre.sss_sel[g] = m->sss_block_count - 1;
		if (m->sss_block_count == 0)
			m->has_sss_blocks = false;
		QRE_MarkDirtyFull (m);
		return false;
	}

	if (poly)
		QRE_SssEditPolyBlock (g, ci, m);
	else
		QRE_SssEditColorBlock (g, ci, m);

	m = qre.group[g];
	{
		int feather = (int)(m->sss_blocks[ci].feather + 0.5f);

		if (QR_GUI_SliderInt ("sss_feather", &feather, 0, 128,
		                      "Softens this SSS block's mask edge over this many pixels."))
		{
			m->sss_blocks[ci].feather = (float)feather;
			QRE_MarkDirtyFull (m);
		}
	}
	if (QR_GUI_SliderFloat ("sss_factor", &m->sss_blocks[ci].factor, 0.0f, 2.0f,
	                        "Scales this SSS block's mask weight (0..2)."))
		QRE_MarkDirtyFull (m);

	return true;
}

static rt_sss_block_t *QRE_SssAppendNew (int g, qboolean polygon)
{
	rt_material_t  *m;
	rt_sss_block_t *block;

	QRE_EnsureLive (g);
	m = qre.group[g];
	block = &m->sss_blocks[m->sss_block_count];
	*block = (rt_sss_block_t){0};
	block->color[0] = 1.0f;
	block->color[1] = 0.35f;
	block->color[2] = 0.2f;
	block->threshold = (m->sss_threshold > 0.0f) ? m->sss_threshold : 0.02f;
	block->feather = m->sss_feather;
	block->factor = 1.0f;
	block->has_threshold = block->has_feather = block->has_factor = true;
	if (polygon)
	{
		block->poly_count = 4;
		block->poly_uv[0][0] = 0.25f; block->poly_uv[0][1] = 0.25f;
		block->poly_uv[1][0] = 0.75f; block->poly_uv[1][1] = 0.25f;
		block->poly_uv[2][0] = 0.75f; block->poly_uv[2][1] = 0.75f;
		block->poly_uv[3][0] = 0.25f; block->poly_uv[3][1] = 0.75f;
	}
	m->sss_block_count++;
	m->has_sss_blocks = true;
	if (!(m->sss_strength > 0.0f))
	{
		m->sss_strength = 1.0f;
		m->has_sss_strength = true;
	}
	QRE_SssSetName (m, block);
	qre.sss_sel[g] = m->sss_block_count - 1;
	QRE_MarkDirtyFull (m);
	return block;
}

static void QRE_SssEditor (int g)
{
	rt_material_t *m = qre.group[g];

	QRE_SssSelectBlock (g, m);
	for (int ci = 0; ci < m->sss_block_count; ci++)
	{
		if (qre.sss_sel[g] != ci)
			continue;
		char id[32];
		q_snprintf (id, sizeof (id), "csss%d", ci);
		QR_GUI_PushID (id);
		const qboolean kept = QRE_SssDrawBlock (g, ci);
		QR_GUI_PopID ();
		if (!kept)
			break;
	}

	m = qre.group[g];
	if (m->sss_block_count < RT_MAT_MAX_SSS_BLOCKS)
	{
		if (QR_GUI_Button ("Add color##sss"))
			QRE_SssAppendNew (g, false);
		QR_GUI_Tooltip ("Add a colour SSS block: scatters where pixels match its colour (up to ten)");
		QR_GUI_SameLine ();
		if (QR_GUI_Button ("Add mask##sss"))
			QRE_SssAppendNew (g, true);
		QR_GUI_Tooltip ("Add a polygon SSS mask: drag UV vertices to select scatter regions (up to ten)");
	}
}

static qboolean QRE_IsSssLocked (const rt_material_t *m, int p)
{
	const qboolean is_sss = (p == PARAM_SSS_TEX || (p >= PARAM_SSS_STRENGTH && p <= PARAM_CSSS));

	return is_sss && (m->material_glass || m->material_water || m->mirror);
}

static qboolean QRE_IsParamLocked (const rt_material_t *m, int p)
{
	if (QRE_IsSssLocked (m, p))
		return true;
	if (p == PARAM_ROUGH)
		return m->mirror && !m->material_glass && !m->material_water;
	if (p == PARAM_LCOLOR)
		return !m->is_light;
	if (p == PARAM_CEMIS)
		return m->filename_emissive[0] != '\0';
	if (p == PARAM_TRANSPARENCY || p == PARAM_GLASS_IOR ||
	    p == PARAM_GLASS_THICKNESS || p == PARAM_GLASS_COLOR)
		return !m->material_glass;
	return false;
}

static void QRE_ParamRow (int g, int p, const rt_material_t *orig)
{
	const char   *label = qre_params[p].label;
	const char   *tip   = qre_params[p].tip;
	// re-read every iteration: the first change of a material that has no
	// yaml entry moves qre.group[g] into the live list (QRE_EnsureLive)
	rt_material_t *m = qre.group[g];
	const qboolean locked = QRE_IsParamLocked (m, p);

	if (locked)
		QR_GUI_PushDisabled (1);

	switch (qre_params[p].type)
	{
	case QRE_T_TEXT:
	{
		char           buf[MAX_OSPATH];
		int            res;
		const qboolean texture_error = QRE_TextureErrorActive (g, p);

		if (texture_error)
			q_strlcpy (buf, qre.texture_error_text, sizeof (buf));
		else
			q_strlcpy (buf, QRE_GetText (m, p), sizeof (buf));
		res = QR_GUI_TexturePath (label, buf, sizeof (buf), tip,
		                          texture_error ? qre.texture_error_reason : NULL);
		if (res & 1)
		{
			// NONE typed by hand means "no texture", as an empty field does.
			// Normalize before the compare: typing NONE into an empty field
			// is not an edit, and it must not create the material.
			if (!q_strcasecmp (buf, "NONE"))
				buf[0] = '\0';
			if (strcmp (buf, QRE_GetText (m, p)))
				QRE_SetText (g, p, buf);
			else if (texture_error)
				QRE_TextureErrorClear ();
		}
		if (res & 2)
			QRE_QueueBrowse (g, p);
		break;
	}
	case QRE_T_FLOAT:
	{
		float       value = QRE_GetFloat (m, p);
		const float step = qre_params[p].step;
		const float grid = (step > 0.0f && step < 0.01f) ? step : 0.01f;

		if (QR_GUI_SliderFloatFmt (label, &value, qre_params[p].min, qre_params[p].max,
		                           grid < 0.01f ? "%.4f" : "%.2f", tip))
		{
			// the panel shows the parameter's precision; a value out of the
			// slider (or typed) is snapped to that grid. A reset does not pass
			// through here, so it restores the snapshot exactly.
			QRE_SetFloat (g, p, roundf (value / grid) * grid);
		}
		break;
	}
	case QRE_T_INT:
	{
		int value = QRE_GetInt (m, p);

		if (QR_GUI_SliderInt (label, &value, (int)qre_params[p].min, (int)qre_params[p].max, tip))
			QRE_SetInt (g, p, value);
		break;
	}
	case QRE_T_BOOL:
	{
		int value = QRE_GetBool (m, p) ? 1 : 0;
		if (QR_GUI_Checkbox (label, &value, tip))
			QRE_SetBool (g, p, value != 0);
		break;
	}
	case QRE_T_COLOR:
	{
		qboolean enabled;
		float    rgb[3];
		float    old_rgb[3];
		int      en;
		int      c;

		QRE_GetColor (m, p, &enabled, rgb);
		VectorCopy (rgb, old_rgb);
		en = enabled ? 1 : 0;

		if (QR_GUI_ColorHex (label, rgb, &en, tip))
		{
			if (!en)
			{
				QRE_SetColorEnabled (g, p, false);
			}
			else
			{
				QRE_SetColorEnabled (g, p, true);
				for (c = 0; c < 3; c++)
					if (rgb[c] != old_rgb[c])
						QRE_SetColorChannel (g, p, c, rgb[c]);
			}
		}
		break;
	}
	case QRE_T_COMBO:
	{
		if (p == PARAM_MATTYPE)
		{
			int idx = QRE_GetInt (m, p);

			if (QR_GUI_Combo (label, &idx, qre_mat_types, (int)countof (qre_mat_types), tip))
				QRE_SetInt (g, p, idx);
			break;
		}

		{
			int idx = QRE_GetInt (m, p) + 1;

			if (QR_GUI_Combo (label, &idx, qre_emissive_blends, (int)countof (qre_emissive_blends), tip))
				QRE_SetInt (g, p, idx - 1);
		}
		break;
	}
	default:
		break;
	}

	// Reset one parameter to the state it had when the editor started
	// (or to the defaults, for a material the editor created itself).
	m = qre.group[g];
	if (QR_GUI_ResetButton (label, !locked && QRE_ParamChanged (m, orig, p)))
		QRE_ResetParam (g, p, orig);

	if (locked)
		QR_GUI_PopDisabled ();
}

static qboolean QRE_ShouldSkipParam (const rt_material_t *m, int p)
{
	if (p >= PARAM_LSTYLES && p <= PARAM_EPROJ && !m->is_light)
		return true;

	if (p == PARAM_LSHAFTS && !m->is_light)
		return true;

	if (p >= PARAM_LSHAFTS_POWER && p <= PARAM_LSHAFTS_FALLOFF && (!m->is_light || !m->light_shafts))
		return true;

	return (p == PARAM_EFACTOR || p == PARAM_EBLEND) && m->filename_emissive[0] == '\0';
}

static void QRE_ParamWidgets (int g)
{
	rt_material_t        defbuf;
	const rt_material_t *orig = QRE_OriginalOf (qre.group[g], &defbuf);
	const char          *section = NULL;
	int                  p;

	for (p = 0; p < PARAM_COUNT; p++)
	{
		if (QRE_ShouldSkipParam (qre.group[g], p))
			continue;

		if (qre_params[p].section && (!section || strcmp (section, qre_params[p].section)))
		{
			section = qre_params[p].section;
			if (section[0])
				QR_GUI_SectionHeader (section);
			else
				QR_GUI_Separator ();
		}

		QRE_ParamRow (g, p, orig);

		// The Emissive blocks sit right under the color_emissive checkbox row
		// (its own row is the one just drawn); without the checkbox there are
		// none.
		if (p == PARAM_CEMIS && qre.group[g]->has_color_emissive)
		{
			QRE_EmissiveEditor (g);
		}
		else if (p == PARAM_CSSS && qre.group[g]->has_sss_blocks)
		{
			QRE_SssEditor (g);
		}
	}
}

static void QRE_PanelActionRow (void (*on_exit)(void))
{
	int torch = qre.torch ? 1 : 0;

	if (QR_GUI_Checkbox ("torch mode", &torch,
	                     "A small light on the editor camera to see by until the map has light."))
		qre.torch = torch ? true : false;

	if (QR_GUI_Button ("Save"))
		QRE_Apply ();
	QR_GUI_SameLine ();
	if (QR_GUI_Button ("Cancel"))
		QRE_Cancel ();
	QR_GUI_SameLine ();
	if (QR_GUI_Button ("Exit"))
		on_exit ();
	QR_GUI_Separator ();
	QR_GUI_BeginScroll ();
}

#define QRE_SNAPSHOT_MAX 256

static const struct
{
	const char *name;
	float       min, max;
	const char *tip;
} qre_water[] = {
	{ "rt_water_speed",       0.0f,   2.0f, "How fast the water waves travel." },
	{ "rt_water_normstren",   0.0f,   4.0f, "How strongly the water's normal map bends the surface." },
	{ "rt_water_normsharp",   0.0f,  16.0f, "Sharpness of the water's normal map: higher tightens the ripple pattern." },
	{ "rt_water_scale",       0.0f,   4.0f, "Scale of the wave pattern over the water: larger stretches the waves." },
};

static char     qre_water_snapshot[countof (qre_water)][QRE_SNAPSHOT_MAX];
static qboolean qre_water_snapshot_set[countof (qre_water)];
static char     qre_water_disk_snapshot[countof (qre_water)][QRE_SNAPSHOT_MAX];
static qboolean qre_water_disk_snapshot_set[countof (qre_water)];
// the two colour cvars are snapshotted as strings, like every other value: the
// editor's own writer rounds floats to integers, so a float snapshot could not
// reproduce a hand-authored value and the session never settled
static char     qre_water_color_snapshot[QRE_SNAPSHOT_MAX];
static qboolean qre_water_color_snapshot_set;
static char     qre_water_color_disk_snapshot[QRE_SNAPSHOT_MAX];
static qboolean qre_water_color_disk_snapshot_set;
static char     qre_acid_color_snapshot[QRE_SNAPSHOT_MAX];
static qboolean qre_acid_color_snapshot_set;
static char     qre_acid_color_disk_snapshot[QRE_SNAPSHOT_MAX];
static qboolean qre_acid_color_disk_snapshot_set;

static const char *const qre_mat_cvars[] = {
	"rt_dtal_clearance",
	"rt_dtal_maxpolys",
	"rt_dtal_minarea",
	"rt_dtal_proxy",
	"rt_dtal_proxy_minarea",
	"rt_dtal_proxy_model_minarea",
	"rt_dtal_groups",
	"rt_dtal_spacing",
	"rt_dtal_maxgroups",
	"rt_level_light_maxpolys",
	"rt_dtal_debug",
	"rt_dtal_model_minarea",
	"rt_dtal_model_maxpolys",
	"rt_dtal_model_budget",
	"rt_light_shafts",
	"rt_light_shafts_intensity",
	"rt_light_shafts_resolution",
};

static char     qre_mat_cvar_snapshot[countof (qre_mat_cvars)][QRE_SNAPSHOT_MAX];
static qboolean qre_mat_cvar_snapshot_set[countof (qre_mat_cvars)];
static char     qre_mat_cvar_disk_snapshot[countof (qre_mat_cvars)][QRE_SNAPSHOT_MAX];
static qboolean qre_mat_cvar_disk_snapshot_set[countof (qre_mat_cvars)];

static void QRE_MatCvarsRestore (qboolean to_disk)
{
	const qboolean *set = to_disk ? qre_mat_cvar_disk_snapshot_set : qre_mat_cvar_snapshot_set;
	const char (*snap)[QRE_SNAPSHOT_MAX] = to_disk ? qre_mat_cvar_disk_snapshot : qre_mat_cvar_snapshot;
	int i;

	for (i = 0; i < (int)countof (qre_mat_cvars); i++)
	{
		if (set[i])
			QR_Editor_HostCvarSet (qre_mat_cvars[i], snap[i]);
	}
}

static void QRE_MatCvarReset (const char *name)
{
	int i;

	for (i = 0; i < (int)countof (qre_mat_cvars); i++)
	{
		cvar_t  *var;
		qboolean changed;

		if (strcmp (qre_mat_cvars[i], name))
			continue;

		var = Cvar_FindVar (name);
		changed = var != NULL && qre_mat_cvar_snapshot_set[i] &&
		          strcmp (var->string ? var->string : "", qre_mat_cvar_snapshot[i]) != 0;

		if (QR_GUI_ResetButton (name, changed))
			QR_Editor_HostCvarSet (name, qre_mat_cvar_snapshot[i]);

		return;
	}
}

static void QRE_LightShaftGlobalControls (qboolean material_reset)
{
	int enabled = CVAR_TO_BOOL (rt_light_shafts) ? 1 : 0;

	if (QR_GUI_Checkbox ("rt_light_shafts", &enabled,
	                     "Master switch for the volumetric light shafts of projector materials and custom spot lights."))
		QR_Editor_HostCvarSet ("rt_light_shafts", enabled ? "1" : "0");
	if (material_reset)
		QRE_MatCvarReset ("rt_light_shafts");
}

static void QRE_DrawLightShaftGlobalSection (qboolean material_reset)
{
	QR_GUI_Separator ();
	QR_GUI_SectionHeader ("Light shafts");
	QRE_LightShaftGlobalControls (material_reset);
}

static void QRE_WaterColorSet (const char *name, const float rgb[3])
{
	QR_Editor_HostCvarSet (name, va ("%d %d %d",
	                    (int)(CLAMP (0.0f, rgb[0], 1.0f) * 255.0f + 0.5f),
	                    (int)(CLAMP (0.0f, rgb[1], 1.0f) * 255.0f + 0.5f),
	                    (int)(CLAMP (0.0f, rgb[2], 1.0f) * 255.0f + 0.5f)));
}

static void QRE_TakeWaterSnapshot (qboolean take_disk)
{
	int i;

	for (i = 0; i < (int)countof (qre_water); i++)
	{
		cvar_t *var = Cvar_FindVar (qre_water[i].name);

		if (!var)
		{
			qre_water_snapshot_set[i] = false;
			qre_water_snapshot[i][0] = '\0';
		}
		else
		{
			qre_water_snapshot_set[i] = true;
			q_strlcpy (qre_water_snapshot[i], var->string ? var->string : "", sizeof (qre_water_snapshot[i]));
		}

		if (take_disk)
		{
			qre_water_disk_snapshot_set[i] = qre_water_snapshot_set[i];
			q_strlcpy (qre_water_disk_snapshot[i], qre_water_snapshot[i], sizeof (qre_water_disk_snapshot[i]));
		}
	}

	{
		cvar_t *var = Cvar_FindVar ("rt_water_color");

		qre_water_color_snapshot_set = (var != NULL);
		q_strlcpy (qre_water_color_snapshot, (var && var->string) ? var->string : "", sizeof (qre_water_color_snapshot));
		if (take_disk)
		{
			qre_water_color_disk_snapshot_set = qre_water_color_snapshot_set;
			q_strlcpy (qre_water_color_disk_snapshot, qre_water_color_snapshot, sizeof (qre_water_color_disk_snapshot));
		}

		var = Cvar_FindVar ("rt_water_acidcolor");
		qre_acid_color_snapshot_set = (var != NULL);
		q_strlcpy (qre_acid_color_snapshot, (var && var->string) ? var->string : "", sizeof (qre_acid_color_snapshot));
		if (take_disk)
		{
			qre_acid_color_disk_snapshot_set = qre_acid_color_snapshot_set;
			q_strlcpy (qre_acid_color_disk_snapshot, qre_acid_color_snapshot, sizeof (qre_acid_color_disk_snapshot));
		}
	}

	for (i = 0; i < (int)countof (qre_mat_cvars); i++)
	{
		cvar_t *var = Cvar_FindVar (qre_mat_cvars[i]);

		if (!var)
		{
			qre_mat_cvar_snapshot_set[i] = false;
			qre_mat_cvar_snapshot[i][0] = '\0';
		}
		else
		{
			qre_mat_cvar_snapshot_set[i] = true;
			q_strlcpy (qre_mat_cvar_snapshot[i], var->string ? var->string : "", sizeof (qre_mat_cvar_snapshot[i]));
		}

		if (take_disk)
		{
			qre_mat_cvar_disk_snapshot_set[i] = qre_mat_cvar_snapshot_set[i];
			q_strlcpy (qre_mat_cvar_disk_snapshot[i], qre_mat_cvar_snapshot[i], sizeof (qre_mat_cvar_disk_snapshot[i]));
		}
	}
}

static qboolean QRE_WaterTouched (void)
{
	int   i;

	for (i = 0; i < (int)countof (qre_water); i++)
	{
		cvar_t *var;

		if (!qre_water_snapshot_set[i])
			continue;

		var = Cvar_FindVar (qre_water[i].name);
		if (var && strcmp (var->string ? var->string : "", qre_water_snapshot[i]))
			return true;
	}

	{
		cvar_t *var = Cvar_FindVar ("rt_water_color");

		if (qre_water_color_snapshot_set && var &&
		    strcmp (var->string ? var->string : "", qre_water_color_snapshot))
			return true;

		var = Cvar_FindVar ("rt_water_acidcolor");
		if (qre_acid_color_snapshot_set && var &&
		    strcmp (var->string ? var->string : "", qre_acid_color_snapshot))
			return true;
	}

	for (i = 0; i < (int)countof (qre_mat_cvars); i++)
	{
		cvar_t *var;

		if (!qre_mat_cvar_snapshot_set[i])
			continue;

		var = Cvar_FindVar (qre_mat_cvars[i]);
		if (var && strcmp (var->string ? var->string : "", qre_mat_cvar_snapshot[i]))
			return true;
	}
	return false;
}

static void QRE_WaterRestore (qboolean to_disk)
{
	const qboolean *water_set = to_disk ? qre_water_disk_snapshot_set : qre_water_snapshot_set;
	const char (*water_snap)[QRE_SNAPSHOT_MAX] = to_disk ? qre_water_disk_snapshot : qre_water_snapshot;
	const qboolean  water_color_set = to_disk ? qre_water_color_disk_snapshot_set : qre_water_color_snapshot_set;
	const char     *water_color = to_disk ? qre_water_color_disk_snapshot : qre_water_color_snapshot;
	const qboolean  acid_color_set = to_disk ? qre_acid_color_disk_snapshot_set : qre_acid_color_snapshot_set;
	const char     *acid_color = to_disk ? qre_acid_color_disk_snapshot : qre_acid_color_snapshot;
	int             i;

	for (i = 0; i < (int)countof (qre_water); i++)
	{
		if (water_set[i])
			QR_Editor_HostCvarSet (qre_water[i].name, water_snap[i]);
	}

	if (water_color_set)
		QR_Editor_HostCvarSet ("rt_water_color", water_color);
	if (acid_color_set)
		QR_Editor_HostCvarSet ("rt_water_acidcolor", acid_color);

	QRE_MatCvarsRestore (to_disk);
}

static void QRE_MatWaterSection (void)
{
	int i;

	QR_GUI_Spacing ();
	QR_GUI_Separator ();
	QR_GUI_Label ("Water / Acid");
	QR_GUI_Spacing ();

	for (i = 0; i < (int)countof (qre_water); i++)
	{
		cvar_t *var = Cvar_FindVar (qre_water[i].name);
		float   value;
		qboolean changed;

		if (!var)
		{
			QR_GUI_LabelDim (va ("%s: no such cvar", qre_water[i].name));
			continue;
		}

		value = var->value;
		if (QR_GUI_SliderFloat (qre_water[i].name, &value, qre_water[i].min, qre_water[i].max, qre_water[i].tip))
			QR_Editor_HostCvarSet (qre_water[i].name, va ("%.4g", value));

		changed = qre_water_snapshot_set[i] &&
		          strcmp (var->string ? var->string : "", qre_water_snapshot[i]) != 0;
		if (QR_GUI_ResetButton (qre_water[i].name, changed))
			QR_Editor_HostCvarSet (qre_water[i].name, qre_water_snapshot[i]);
	}

	{
		float   rgb[3];
		cvar_t *var;

		var = Cvar_FindVar ("rt_water_color");
		RT_GetWaterColor (rgb);
		if (QR_GUI_ColorHex ("rt_water_color", rgb, NULL, "The color of the water surface."))
			QRE_WaterColorSet ("rt_water_color", rgb);
		if (QR_GUI_ResetButton ("rt_water_color",
		                        qre_water_color_snapshot_set && var &&
		                        strcmp (var->string ? var->string : "", qre_water_color_snapshot) != 0))
			QR_Editor_HostCvarSet ("rt_water_color", qre_water_color_snapshot);

		var = Cvar_FindVar ("rt_water_acidcolor");
		RT_GetAcidColor (rgb);
		if (QR_GUI_ColorHex ("rt_water_acidcolor", rgb, NULL, "The color of the acid."))
			QRE_WaterColorSet ("rt_water_acidcolor", rgb);
		if (QR_GUI_ResetButton ("rt_water_acidcolor",
		                        qre_acid_color_snapshot_set && var &&
		                        strcmp (var->string ? var->string : "", qre_acid_color_snapshot) != 0))
			QR_Editor_HostCvarSet ("rt_water_acidcolor", qre_acid_color_snapshot);
	}

	QR_GUI_Spacing ();
	QR_GUI_LabelDim ("the water, acid and DTAL values are saved to the config by Save; Cancel puts them back");
}

static void QRE_MatSystemTab (void)
{
	static const char *const dbg_modes[] = { "off", "wireframe", "normals", "lod" };
	float                     value;
	int                       dbg = CVAR_TO_INT32 (rt_dtal_debug);
	int                       maxpolys;

	{
		int pause = qre.pause_world ? 1 : 0;

		if (QR_GUI_Checkbox ("Pause world", &pause,
		                     "Hold the server and the client clock while the editor runs, so poses, doors, the water and the clouds stand still (on by default). Off, the world keeps running around the editor camera (the player still does not move), and the pause state the world had is given back when the editor closes."))
			QRE_SetWorldPaused (pause != 0);

		QR_GUI_Separator ();
	}

	QRE_DrawLightShaftGlobalSection (true);
	QR_GUI_Separator ();

	if (dbg < 0 || dbg > 3)
		dbg = 0;
	if (QR_GUI_Combo ("debug DTAL", &dbg, dbg_modes, (int)countof (dbg_modes),
	                  "Draw the triangle area lights of the scene: the polygons (wireframe) or their centers and normals. The DTAL grid groups are drawn the same way, as their member patches and their parents; the wireframe and normal modes draw the effective set, where a group merged into an LOD node is represented by the node, and `lod` draws the formed LOD itself: an arrow on every published node, an arrow on every merged group with a link to the node that absorbed it, and an arrow on every group still individual (rt_dtal_debug)."))
		QR_Editor_HostCvarSet ("rt_dtal_debug", va ("%d", dbg));

	QRE_MatCvarReset ("rt_dtal_debug");

	{
		int proxy = CVAR_TO_BOOL (rt_dtal_proxy) ? 1 : 0;

		if (QR_GUI_Checkbox ("small emitters light as one dlight", &proxy,
		                     "An emitter under the two area thresholds below lights as one synthesized dlight of its own -- the sphere of its patches' area, at their power-weighted centroid, as a spot along their normal when the source casts in a cone -- instead of being dropped (rt_dtal_proxy). Off, the thresholds drop their emitters and nothing is synthesized."))
			QR_Editor_HostCvarSet ("rt_dtal_proxy", proxy ? "1" : "0");

		QRE_MatCvarReset ("rt_dtal_proxy");
	}

	QR_GUI_Spacing ();

	QR_GUI_SectionHeader ("DTAL (BSP)");

	value = CVAR_TO_FLOAT (rt_dtal_clearance);
	if (QR_GUI_SliderFloat ("rt_dtal_clearance", &value, 0.0f, 16.0f,
	                        "A DTAL polygon facing solid geometry within this many units is not created (0 off)."))
		QR_Editor_HostCvarSet ("rt_dtal_clearance", va ("%.4g", value));

	QRE_MatCvarReset ("rt_dtal_clearance");

	maxpolys = CVAR_TO_INT32 (rt_dtal_maxpolys);
	if (QR_GUI_SliderInt ("rt_dtal_maxpolys", &maxpolys, 0, 64,
	                      "Caps one surface's DTAL pieces, the largest kept (0 = no cuts)."))
		QR_Editor_HostCvarSet ("rt_dtal_maxpolys", va ("%d", maxpolys));

	QRE_MatCvarReset ("rt_dtal_maxpolys");

	value = CVAR_TO_FLOAT (rt_dtal_minarea);
	if (QR_GUI_SliderFloat ("rt_dtal_minarea", &value, 0.0f, 1024.0f,
	                        "An emitter under this area, in world units squared, lights as one synthesized dlight instead of an area light: a small DTAL polygon of its own, and a DTAL grid group whose patches add up to less than this (0 off; with rt_dtal_proxy off such emitters are dropped instead)."))
		QR_Editor_HostCvarSet ("rt_dtal_minarea", va ("%.4g", value));

	QRE_MatCvarReset ("rt_dtal_minarea");

	value = CVAR_TO_FLOAT (rt_dtal_proxy_minarea);
	if (QR_GUI_SliderFloat ("rt_dtal_proxy_minarea", &value, 0.0f, q_max (1.0f, CVAR_TO_FLOAT (rt_dtal_minarea)),
	                        "A proxy is made only for an emitter at least this big, in world units squared, so a crowd of specks is dropped rather than lit; never more than rt_dtal_minarea (0 = every emitter under the threshold becomes one)."))
		QR_Editor_HostCvarSet ("rt_dtal_proxy_minarea", va ("%.4g", value));

	QRE_MatCvarReset ("rt_dtal_proxy_minarea");

	{
		int groupMode = CVAR_TO_INT32 (rt_dtal_groups);

		if (QR_GUI_SliderInt ("rt_dtal_groups", &groupMode, 0, 2,
		                      "0 keeps one light per admitted DTAL piece; 1 merges compatible pieces per grid cell; 2 builds the same patches with one member per parent, for comparisons."))
			QR_Editor_HostCvarSet ("rt_dtal_groups", va ("%d", groupMode));

		QRE_MatCvarReset ("rt_dtal_groups");
	}

	value = CVAR_TO_FLOAT (rt_dtal_spacing);
	if (QR_GUI_SliderFloat ("rt_dtal_spacing", &value, 1.0f, 1024.0f,
	                        "Edge of the world-aligned grid cell a DTAL group lives in, in world units."))
		QR_Editor_HostCvarSet ("rt_dtal_spacing", va ("%.4g", value));

	QRE_MatCvarReset ("rt_dtal_spacing");

	maxpolys = CVAR_TO_INT32 (rt_dtal_maxgroups);
	if (QR_GUI_SliderInt ("rt_dtal_maxgroups", &maxpolys, 0, 8192,
	                      "Caps the grid groups of the map: a group is a light of the light array, so a finer spacing reaches this budget and the map keeps its per-piece lights instead (0 = the engine's own ceiling)."))
		QR_Editor_HostCvarSet ("rt_dtal_maxgroups", va ("%d", maxpolys));

	QRE_MatCvarReset ("rt_dtal_maxgroups");

	QR_GUI_SectionHeader ("DTAL (models)");

	value = CVAR_TO_FLOAT (rt_dtal_model_minarea);
	if (QR_GUI_SliderFloat ("rt_dtal_model_minarea", &value, 0.0f, 100.0f,
	                        "A model's DTAL piece under this percentage of its bounding box face is not an area light: the model's small pieces light as one synthesized dlight (0 off; with rt_dtal_proxy off such pieces are dropped instead)."))
		QR_Editor_HostCvarSet ("rt_dtal_model_minarea", va ("%.4g", value));

	QRE_MatCvarReset ("rt_dtal_model_minarea");

	value = CVAR_TO_FLOAT (rt_dtal_proxy_model_minarea);
	if (QR_GUI_SliderFloat ("rt_dtal_proxy_model_minarea", &value, 0.0f,
	                        q_max (1.0f, CVAR_TO_FLOAT (rt_dtal_model_minarea)),
	                        "A model's proxy is made only for its small pieces adding up to at least this percentage of the model's bounding box face; never more than rt_dtal_model_minarea (0 = all of them)."))
		QR_Editor_HostCvarSet ("rt_dtal_proxy_model_minarea", va ("%.4g", value));

	QRE_MatCvarReset ("rt_dtal_proxy_model_minarea");

	maxpolys = CVAR_TO_INT32 (rt_dtal_model_maxpolys);
	if (QR_GUI_SliderInt ("rt_dtal_model_maxpolys", &maxpolys, 0, 64,
	                      "Caps one model's DTAL pieces, the largest kept (0 = no cuts)."))
		QR_Editor_HostCvarSet ("rt_dtal_model_maxpolys", va ("%d", maxpolys));

	QRE_MatCvarReset ("rt_dtal_model_maxpolys");

	maxpolys = CVAR_TO_INT32 (rt_dtal_model_budget);
	if (QR_GUI_SliderInt ("rt_dtal_model_budget", &maxpolys, 0, 4096,
	                      "Caps the DTAL pieces every model of a frame may upload, the largest ranked first (0 = none)."))
		QR_Editor_HostCvarSet ("rt_dtal_model_budget", va ("%d", maxpolys));

	QRE_MatCvarReset ("rt_dtal_model_budget");

	maxpolys = CVAR_TO_INT32 (rt_level_light_maxpolys);
	if (QR_GUI_SliderInt ("rt_level_light_maxpolys", &maxpolys, 0, 64,
	                      "Caps the DTAL pieces one of the level's own light models (see rt_level_light_models) uploads: a torch flame is one or two pieces, not the crowd of micro-sources a character model may spend."))
		QR_Editor_HostCvarSet ("rt_level_light_maxpolys", va ("%d", maxpolys));

	QRE_MatCvarReset ("rt_level_light_maxpolys");

	QRE_MatWaterSection ();
}

static int QRE_CompareModelNames (const void *a, const void *b)
{
	const qmodel_t *ma = *(qmodel_t *const *) a;
	const qmodel_t *mb = *(qmodel_t *const *) b;

	return q_strcasecmp (ma->name, mb->name);
}

static void QRE_EntityListAdd (qmodel_t **list, int *count, qmodel_t *model)
{
	int i;

	if (*count >= QRE_ENTITY_MAX)
		return;

	for (i = 0; i < *count; i++)
		if (list[i] == model)
			return;

	list[(*count)++] = model;
}

static void QRE_BuildEntityLists (void)
{
	int i;

	qre.entity_weapon_count = 0;

	for (i = 1; i < MAX_MODELS; i++)
	{
		qmodel_t   *m = cl.model_precache[i];
		const char *base;

		if (!m || m->type != mod_alias)
			continue;

		base = COM_SkipPath (m->name);
		if (!q_strncasecmp (base, "v_", 2))
			QRE_EntityListAdd (qre.entity_weapons, &qre.entity_weapon_count, m);
	}

	if (cl.viewent.model && cl.viewent.model->type == mod_alias)
		QRE_EntityListAdd (qre.entity_weapons, &qre.entity_weapon_count, cl.viewent.model);

	qsort (qre.entity_weapons, (size_t) qre.entity_weapon_count, sizeof (qre.entity_weapons[0]),
	       QRE_CompareModelNames);

	qre.entity_list_built = true;
}

typedef struct
{
	const char *model;
	const char *animation;
	int         first;
	int         last;
} qre_weapon_anim_t;

static const qre_weapon_anim_t qre_weapon_anims[] = {
	{ "progs/v_axe.mdl",   "idle",     0, 0 },
	{ "progs/v_axe.mdl",   "attack",   1, 4 },
	{ "progs/v_axe.mdl",   "attack 2", 5, 8 },
	{ "progs/v_shot.mdl",  "idle",     0, 0 },
	{ "progs/v_shot.mdl",  "fire",     1, 6 },
	{ "progs/v_shot2.mdl", "idle",     0, 0 },
	{ "progs/v_shot2.mdl", "fire",     1, 6 },
	{ "progs/v_nail.mdl",  "idle",     0, 0 },
	{ "progs/v_nail.mdl",  "fire",     1, 8 },
	{ "progs/v_nail2.mdl", "idle",     0, 0 },
	{ "progs/v_nail2.mdl", "fire",     1, 8 },
	{ "progs/v_rock.mdl",  "idle",     0, 0 },
	{ "progs/v_rock.mdl",  "fire",     1, 6 },
	{ "progs/v_rock2.mdl", "idle",     0, 0 },
	{ "progs/v_rock2.mdl", "fire",     1, 6 },
	{ "progs/v_light.mdl", "idle",     0, 0 },
	{ "progs/v_light.mdl", "fire",     1, 4 },
};

static void QRE_BuildWeaponAnims (qmodel_t *model, aliashdr_t *hdr)
{
	int i;

	qre.entity_anim_count = 0;

	for (i = 0; i < (int) countof (qre_weapon_anims) && qre.entity_anim_count < QRE_ANIM_MAX; i++)
	{
		const qre_weapon_anim_t *a = &qre_weapon_anims[i];
		qre_anim_t              *dst;

		if (q_strcasecmp (a->model, model->name))
			continue;

		dst = &qre.entity_anims[qre.entity_anim_count++];
		dst->name = a->animation;
		dst->first = (a->first < hdr->numframes) ? a->first : 0;
		dst->last = (a->last < hdr->numframes) ? a->last : hdr->numframes - 1;
		if (dst->last < dst->first)
			dst->last = dst->first;
	}

	if (qre.entity_anim_count == 0 && hdr->numframes > 0)
	{
		qre.entity_anims[0].name = "frames";
		qre.entity_anims[0].first = 0;
		qre.entity_anims[0].last = hdr->numframes - 1;
		qre.entity_anim_count = 1;
	}

	qre.entity_anim = 0;
	qre.entity_frame = (qre.entity_anim_count > 0) ? qre.entity_anims[0].first : 0;
}

static void QRE_SelectEntityModel (qmodel_t *model)
{
	aliashdr_t  *hdr;
	gltexture_t *glt;

	if (!model)
		return;

	hdr = (aliashdr_t *) Mod_Extradata (model);
	glt = (hdr && hdr->numskins > 0) ? hdr->gltextures[0][0] : NULL;
	if (!hdr || !glt || !glt->name[0])
	{
		QRE_Notify ("'%s' has no skin texture to edit", model->name);
		return;
	}

	QRE_BuildWeaponAnims (model, hdr);

	qre.entity_sel_model = model;
	qre.entity_preview_model = model;

	QRE_OpenMaterial (model, NULL, NULL, glt);
}

#define QRE_TEXLIST_MAX 2048

typedef struct
{
	char base[MAX_QPATH];
	char open_name[MAX_QPATH];
	int  frames;
} qre_texentry_t;

static qre_texentry_t qre_texentries[QRE_TEXLIST_MAX];
static char           qre_texlabels[QRE_TEXLIST_MAX][MAX_QPATH + 16];
static unsigned int   qre_texlist_revision;
static int            qre_texlist_count;

#define QRE_TEXTBROWSER_MAX 32768
#define QRE_TEXTBROWSER_ORIGIN_MAX 64
#define QRE_TEXTBROWSER_PREVIEW_BATCH 32
#define QRE_TEXPREVIEW_KEY  (MAX_QPATH * 2 + 2)

enum
{
	QRE_TB_LOADED,
	QRE_TB_FILE,
};

typedef struct
{
	char          names[QRE_TEXTBROWSER_MAX][MAX_QPATH];
	char          sources[QRE_TEXTBROWSER_MAX][32];
	char          assets[QRE_TEXTBROWSER_MAX][MAX_QPATH];
	char          trees[QRE_TEXTBROWSER_MAX][MAX_QPATH];
	int           offsets[QRE_TEXTBROWSER_MAX];
	int           widths[QRE_TEXTBROWSER_MAX];
	int           heights[QRE_TEXTBROWSER_MAX];
	int           filepos[QRE_TEXTBROWSER_MAX];
	unsigned short origins[QRE_TEXTBROWSER_MAX];
	unsigned char kinds[QRE_TEXTBROWSER_MAX];
	int           order[QRE_TEXTBROWSER_MAX];
	int           entry_index[QRE_TEXTBROWSER_MAX];
	const char   *items[QRE_TEXTBROWSER_MAX];
	const char   *item_sources[QRE_TEXTBROWSER_MAX];
	const char   *item_trees[QRE_TEXTBROWSER_MAX];
	char          origin_paths[QRE_TEXTBROWSER_ORIGIN_MAX][MAX_OSPATH];
	unsigned char origin_is_pak[QRE_TEXTBROWSER_ORIGIN_MAX];
	int           origin_count;
	int           count;
	int           raw_count;
	unsigned int  revision;
} qre_textbrowser_catalog_t;

static qre_textbrowser_catalog_t  qre_textbrowser_catalogs[2];
static qre_textbrowser_catalog_t *qre_textbrowser_active = &qre_textbrowser_catalogs[0];
static qre_textbrowser_catalog_t *qre_textbrowser_building = &qre_textbrowser_catalogs[1];
static qre_textbrowser_catalog_t *qre_textbrowser_sort_catalog;
static qboolean                   qre_textbrowser_built;
static qboolean                   qre_textbrowser_loading;
static qboolean                   qre_textbrowser_build_wanted;
static task_handle_t              qre_textbrowser_build_task = INVALID_TASK_HANDLE;
static unsigned int               qre_textbrowser_build_generation;

typedef struct
{
	char name[MAX_QPATH];
	int  filepos;
	int  filelen;
} qre_textbrowser_pakfile_t;

typedef struct
{
	char                     filename[MAX_OSPATH];
	char                     source[32];
	int                      numfiles;
	qre_textbrowser_pakfile_t *files;
} qre_textbrowser_pak_t;

typedef struct
{
	char filename[MAX_OSPATH];
	char source[32];
} qre_textbrowser_dir_t;

typedef struct
{
	char name[MAX_QPATH];
	char source[32];
} qre_textbrowser_pkzfile_t;

typedef struct
{
	atomic_uint32_t          cancel;
	atomic_uint32_t          done;
	int                      generation;
	qre_textbrowser_catalog_t *catalog;
	qre_textbrowser_pak_t     paks[QRE_TEXTBROWSER_ORIGIN_MAX];
	int                       numpaks;
	qre_textbrowser_dir_t     dirs[QRE_TEXTBROWSER_ORIGIN_MAX];
	int                       numdirs;
	qre_textbrowser_pkzfile_t *pkz;
	int                        numpkz;
	int                        maxpkz;
	char                     (*loaded)[MAX_QPATH];
	int                        numloaded;
} qre_textbrowser_build_job_t;

static qre_textbrowser_build_job_t *qre_textbrowser_build_job;

typedef struct
{
	char         key[QRE_TEXPREVIEW_KEY];
	char         asset[MAX_QPATH];
	char         origin[MAX_OSPATH];
	int          item;
	int          kind;
	int          packed;
	int          filepos;
	int          offset;
	int          width;
	int          height;
	unsigned int request_id;
} qre_textbrowser_preview_request_t;

typedef struct
{
	qre_textbrowser_preview_request_t request;
	byte                             *thumb;
	int                               width;
	int                               height;
	qboolean                          ready;
} qre_textbrowser_preview_result_t;

typedef struct
{
	atomic_uint32_t                cancel;
	atomic_uint32_t                done;
	unsigned int                   epoch;
	int                            count;
	qre_textbrowser_preview_request_t requests[QRE_TEXTBROWSER_PREVIEW_BATCH];
	qre_textbrowser_preview_result_t  results[QRE_TEXTBROWSER_PREVIEW_BATCH];
} qre_textbrowser_preview_job_t;

#define QRE_TEXPREVIEW_SIZE 128
#define QRE_TEXPREVIEW_MAX  512

typedef struct
{
	char        key[QRE_TEXPREVIEW_KEY];
	QrMaterial  mat;
	byte       *pixels;
	int         w, h;
	int         item;
	unsigned    last_frame;
	unsigned int request_id;
} qre_texpreview_t;

static qre_texpreview_t        qre_texpreviews[QRE_TEXPREVIEW_MAX];
static unsigned char           qre_textbrowser_preview_state[QRE_TEXTBROWSER_MAX];
static qre_textbrowser_preview_request_t qre_textbrowser_preview_queue[QRE_TEXPREVIEW_MAX];
static int                     qre_textbrowser_preview_queue_count;
static qre_textbrowser_preview_job_t *qre_textbrowser_preview_job;
static task_handle_t           qre_textbrowser_preview_task = INVALID_TASK_HANDLE;
static unsigned int            qre_textbrowser_preview_request_id;
static unsigned int            qre_textbrowser_preview_epoch;

#define qre_textbrowser_names        (qre_textbrowser_active->names)
#define qre_textbrowser_sources      (qre_textbrowser_active->sources)
#define qre_textbrowser_assets       (qre_textbrowser_active->assets)
#define qre_textbrowser_trees        (qre_textbrowser_active->trees)
#define qre_textbrowser_offsets      (qre_textbrowser_active->offsets)
#define qre_textbrowser_widths       (qre_textbrowser_active->widths)
#define qre_textbrowser_heights      (qre_textbrowser_active->heights)
#define qre_textbrowser_filepos      (qre_textbrowser_active->filepos)
#define qre_textbrowser_origins      (qre_textbrowser_active->origins)
#define qre_textbrowser_kinds        (qre_textbrowser_active->kinds)
#define qre_textbrowser_entry_index  (qre_textbrowser_active->entry_index)
#define qre_textbrowser_items        (qre_textbrowser_active->items)
#define qre_textbrowser_item_sources (qre_textbrowser_active->item_sources)
#define qre_textbrowser_item_trees   (qre_textbrowser_active->item_trees)
#define qre_textbrowser_count        (qre_textbrowser_active->count)
#define qre_textbrowser_raw_count    (qre_textbrowser_active->raw_count)
#define qre_textbrowser_revision     (qre_textbrowser_active->revision)

static void QRE_TextureBrowserPumpBuild (void);
static void QRE_TexturePreviewPump (void);
static void QRE_TextureBrowserBuildWorker (void *payload);
static void QRE_TexturePreviewWorker (void *payload);

static void QRE_TexturePreviewClear (void)
{
	int i;

	for (i = 0; i < QRE_TEXPREVIEW_MAX; i++)
	{
		qre_texpreview_t *slot = &qre_texpreviews[i];

		if (slot->mat != QR_NO_MATERIAL)
			qrDestroyMaterial (vulkan_globals.instance, slot->mat);
		if (slot->pixels)
			Mem_Free (slot->pixels);
		memset (slot, 0, sizeof (*slot));
		slot->item = -1;
	}

	memset (qre_textbrowser_preview_state, 0, sizeof (qre_textbrowser_preview_state));
	qre_textbrowser_preview_queue_count = 0;
	qre_textbrowser_preview_epoch++;
	if (qre_textbrowser_preview_job)
		Atomic_StoreUInt32 (&qre_textbrowser_preview_job->cancel, 1);
}

static byte *QRE_TexturePreviewLoadImageSafe (const char *asset, int *width, int *height);

static byte *QRE_TextureBrowserLoadEntry (int raw, int *width, int *height)
{
	const char *name = qre_textbrowser_names[raw];
	const char *asset = qre_textbrowser_assets[raw];
	const int   origin = qre_textbrowser_origins[raw];
	const char *origin_path = (origin >= 0 && origin < qre_textbrowser_active->origin_count)
	                          ? qre_textbrowser_active->origin_paths[origin] : NULL;
	const int   packed = (origin >= 0 && origin < qre_textbrowser_active->origin_count)
	                     ? qre_textbrowser_active->origin_is_pak[origin] : 0;

	switch (qre_textbrowser_kinds[raw])
	{
	case QRE_TB_LOADED:
	{
		gltexture_t *source = TexMgr_FindTextureByNormalizedName (name);
		byte        *pixels = source ? TexMgr_LoadRgbaForPreview (source, width, height) : NULL;

		if (!pixels)
			pixels = QRE_TexturePreviewLoadImageSafe (name, width, height);
		return pixels;
	}
	case QRE_TB_FILE:
		if (origin_path && !packed)
		{
			char path[MAX_OSPATH];

			if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", origin_path, asset) < sizeof (path))
				return Image_LoadImageOSPath (path, width, height);
		}
		return QRE_TexturePreviewLoadImageSafe (asset, width, height);
	default:
		return NULL;
	}
}

static qboolean QRE_TextureBrowserHasName (const char *name)
{
	int i;

	if (!name || !name[0])
		return false;

	for (i = 0; i < qre_textbrowser_raw_count; i++)
	{
		if (qre_textbrowser_kinds[i] == QRE_TB_FILE &&
		    !q_strcasecmp (qre_textbrowser_names[i], name))
			return true;
	}

	return false;
}

static byte *QRE_TextureBrowserResolve (const char *name, int *width, int *height)
{
	int i;

	if (!name || !name[0])
		return NULL;

	for (i = 0; i < qre_textbrowser_raw_count; i++)
	{
		if (!q_strcasecmp (qre_textbrowser_names[i], name))
			return QRE_TextureBrowserLoadEntry (i, width, height);
	}

	return NULL;
}

static void QRE_TexturePreviewKey (int item, char *out, size_t outsize)
{
	const int raw = qre_textbrowser_entry_index[item];

	q_snprintf (out, outsize, "%s|%s", qre_textbrowser_sources[raw], qre_textbrowser_names[raw]);
}

static qre_texpreview_t *QRE_TexturePreviewFindSlot (const char *key)
{
	int i;

	for (i = 0; i < QRE_TEXPREVIEW_MAX; i++)
	{
		if (key && !strcmp (qre_texpreviews[i].key, key))
			return &qre_texpreviews[i];
	}

	return NULL;
}

static qre_texpreview_t *QRE_TexturePreviewTakeSlot (const char *key)
{
	qre_texpreview_t *slot;
	int               i, victim = -1;

	slot = QRE_TexturePreviewFindSlot (key);
	if (slot)
		return slot;

	for (i = 0; i < QRE_TEXPREVIEW_MAX; i++)
	{
		if (!qre_texpreviews[i].key[0])
		{
			victim = i;
			break;
		}
		if (victim < 0 || qre_texpreviews[i].last_frame < qre_texpreviews[victim].last_frame)
			victim = i;
	}

	if (victim < 0 || qre_texpreviews[victim].last_frame >= (unsigned)host_framecount)
		return NULL;

	slot = &qre_texpreviews[victim];
	if (slot->item >= 0 && slot->item < qre_textbrowser_count)
		qre_textbrowser_preview_state[slot->item] = 0;
	if (slot->mat != QR_NO_MATERIAL)
	{
		qrDestroyMaterial (vulkan_globals.instance, slot->mat);
		slot->mat = QR_NO_MATERIAL;
	}
	if (slot->pixels)
	{
		Mem_Free (slot->pixels);
		slot->pixels = NULL;
	}
	memset (slot, 0, sizeof (*slot));
	slot->item = -1;
	slot->last_frame = (unsigned)host_framecount;
	q_strlcpy (slot->key, key, sizeof (slot->key));
	return slot;
}

static qboolean QRE_TexturePreviewMakeRequest (int item, qre_textbrowser_preview_request_t *request)
{
	const int   raw = qre_textbrowser_entry_index[item];
	const char *name = qre_textbrowser_names[raw];
	const char *source = qre_textbrowser_sources[raw];
	int         chosen = -1;
	int         i;

	for (i = 0; i < qre_textbrowser_raw_count; i++)
	{
		if (qre_textbrowser_kinds[i] == QRE_TB_LOADED || q_strcasecmp (qre_textbrowser_names[i], name))
			continue;
		if (!strcmp (qre_textbrowser_sources[i], source))
		{
			chosen = i;
			break;
		}
	}

	if (chosen < 0)
	{
		for (i = 0; i < qre_textbrowser_raw_count; i++)
		{
			if (qre_textbrowser_kinds[i] != QRE_TB_LOADED &&
			    !q_strcasecmp (qre_textbrowser_names[i], name))
			{
				chosen = i;
				break;
			}
		}
	}

	if (chosen < 0)
		return false;

	memset (request, 0, sizeof (*request));
	QRE_TexturePreviewKey (item, request->key, sizeof (request->key));
	q_strlcpy (request->asset, qre_textbrowser_assets[chosen], sizeof (request->asset));
	request->item = item;
	request->kind = qre_textbrowser_kinds[chosen];
	request->filepos = qre_textbrowser_filepos[chosen];
	request->offset = qre_textbrowser_offsets[chosen];
	request->width = qre_textbrowser_widths[chosen];
	request->height = qre_textbrowser_heights[chosen];

	if (qre_textbrowser_origins[chosen] != 0xffff &&
	    qre_textbrowser_origins[chosen] < qre_textbrowser_active->origin_count)
	{
		const int origin = qre_textbrowser_origins[chosen];

		q_strlcpy (request->origin, qre_textbrowser_active->origin_paths[origin], sizeof (request->origin));
		request->packed = qre_textbrowser_active->origin_is_pak[origin];
	}

	return true;
}

static qboolean QRE_TexturePreviewQueued (const char *key)
{
	int i;

	for (i = 0; i < qre_textbrowser_preview_queue_count; i++)
	{
		if (!strcmp (qre_textbrowser_preview_queue[i].key, key))
			return true;
	}

	if (qre_textbrowser_preview_job)
	{
		for (i = 0; i < qre_textbrowser_preview_job->count; i++)
		{
			if (!strcmp (qre_textbrowser_preview_job->requests[i].key, key))
				return true;
		}
	}

	return false;
}

// Worker-safe image decode: reads bounded bytes from an opened FILE and
// decodes via stb_image without ever touching image.c's global state or
// calling Sys_Error on malformed TGA/PCX/PNG/JPG assets.
static byte *QRE_LoadImageFromFileBounded (FILE *f, int len, int *width, int *height)
{
	byte *buf;
	byte *pixels;
	int   w = 0, h = 0;

	if (!f || len <= 0 || len > (64 * 1024 * 1024))
		return NULL;

	buf = (byte *)Mem_Alloc ((size_t)len);
	if (!buf)
		return NULL;

	if (fread (buf, 1, (size_t)len, f) != (size_t)len)
	{
		Mem_Free (buf);
		return NULL;
	}

	pixels = stbi_load_from_memory (buf, len, &w, &h, NULL, 4);
	Mem_Free (buf);
	if (!pixels || w <= 0 || h <= 0)
	{
		if (pixels)
			Mem_Free (pixels);
		return NULL;
	}

	if (width)
		*width = w;
	if (height)
		*height = h;
	return pixels;
}

static byte *QRE_TexturePreviewLoadImageSafe (const char *asset, int *width, int *height)
{
	static const char *const exts[] = { ".tga", ".png", ".jpg", ".jpeg" };
	char  base[MAX_QPATH];
	char  candidate[MAX_QPATH];
	char *dot;
	FILE *f = NULL;
	int   len;
	int   i;

	if (!asset || !asset[0])
		return NULL;

	len = COM_FOpenFile (asset, &f, NULL);
	if (f)
	{
		byte *pixels = QRE_LoadImageFromFileBounded (f, len, width, height);
		fclose (f);
		return pixels;
	}

	q_strlcpy (base, asset, sizeof (base));
	dot = strrchr (base, '.');
	if (dot)
		*dot = '\0';

	for (i = 0; i < (int)countof (exts); i++)
	{
		if ((size_t)q_snprintf (candidate, sizeof (candidate), "%s%s", base, exts[i]) >= sizeof (candidate))
			continue;
		f = NULL;
		len = COM_FOpenFile (candidate, &f, NULL);
		if (f)
		{
			byte *pixels = QRE_LoadImageFromFileBounded (f, len, width, height);
			fclose (f);
			return pixels;
		}
	}

	return NULL;
}

static byte *QRE_TextureBrowserLoadPreviewRequest (const qre_textbrowser_preview_request_t *request,
                                                   int *width, int *height)
{
	if (request->kind == QRE_TB_FILE)
	{
		if (request->origin[0] && !request->packed)
		{
			char path[MAX_OSPATH];

			if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", request->origin, request->asset) < sizeof (path))
				return Image_LoadImageOSPath (path, width, height);
		}
		return QRE_TexturePreviewLoadImageSafe (request->asset, width, height);
	}

	return NULL;
}

static void QRE_TexturePreviewWorker (void *payload)
{
	qre_textbrowser_preview_job_t *job = *(qre_textbrowser_preview_job_t **)payload;
	int                            i, j;

	if (!job)
		return;

	for (i = 0; i < job->count; i++)
	{
		qre_textbrowser_preview_request_t *request = &job->requests[i];
		qre_textbrowser_preview_result_t  *result = &job->results[i];
		byte                              *pixels;
		byte                              *scaled;
		byte                              *thumb;
		int                                sw = 0, sh = 0, tw, th, ow, oh, ox, oy;
		float                              scale;

		if (Atomic_LoadUInt32 (&job->cancel))
			goto done;

		result->request = *request;
		result->ready = true;
		pixels = QRE_TextureBrowserLoadPreviewRequest (request, &sw, &sh);
		if (!pixels || sw <= 0 || sh <= 0)
		{
			if (pixels)
				Mem_Free (pixels);
			continue;
		}

		scale = (float)QRE_TEXPREVIEW_SIZE / (float)(sw > sh ? sw : sh);
		tw = (int)(sw * scale + 0.5f);
		th = (int)(sh * scale + 0.5f);
		if (tw < 1)
			tw = 1;
		if (th < 1)
			th = 1;

		scaled = (byte *)Mem_Alloc (tw * th * 4);
		thumb = (byte *)Mem_Alloc (QRE_TEXPREVIEW_SIZE * QRE_TEXPREVIEW_SIZE * 4);
		if (!scaled || !thumb)
		{
			Mem_Free (pixels);
			if (scaled)
				Mem_Free (scaled);
			if (thumb)
				Mem_Free (thumb);
			continue;
		}
		memset (thumb, 0, QRE_TEXPREVIEW_SIZE * QRE_TEXPREVIEW_SIZE * 4);

		if (!TexMgr_ResizeRgba (pixels, sw, sh, scaled, tw, th))
		{
			Mem_Free (pixels);
			Mem_Free (scaled);
			Mem_Free (thumb);
			continue;
		}

		ow = tw;
		oh = th;
		ox = (QRE_TEXPREVIEW_SIZE - ow) / 2;
		oy = (QRE_TEXPREVIEW_SIZE - oh) / 2;
		for (j = 0; j < oh; j++)
			memcpy (thumb + ((oy + j) * QRE_TEXPREVIEW_SIZE + ox) * 4,
			        scaled + j * ow * 4, ow * 4);

		Mem_Free (pixels);
		Mem_Free (scaled);

		result->request = *request;
		result->thumb = thumb;
		result->width = QRE_TEXPREVIEW_SIZE;
		result->height = QRE_TEXPREVIEW_SIZE;
		result->ready = true;
	}

done:
	Atomic_StoreUInt32 (&job->done, 1);
}

static void QRE_TexturePreviewSubmit (void)
{
	qre_textbrowser_preview_job_t *job;
	int                            count, i;

	if (qre_textbrowser_preview_task != INVALID_TASK_HANDLE || qre_textbrowser_preview_job)
		return;
	if (qre_textbrowser_preview_queue_count <= 0)
		return;

	count = qre_textbrowser_preview_queue_count;
	if (count > QRE_TEXTBROWSER_PREVIEW_BATCH)
		count = QRE_TEXTBROWSER_PREVIEW_BATCH;

	job = (qre_textbrowser_preview_job_t *)Mem_Alloc (sizeof (*job));
	if (!job)
		return;

	job->epoch = qre_textbrowser_preview_epoch;
	job->count = count;
	for (i = 0; i < count; i++)
		job->requests[i] = qre_textbrowser_preview_queue[i];

	qre_textbrowser_preview_queue_count -= count;
	if (qre_textbrowser_preview_queue_count > 0)
		memmove (qre_textbrowser_preview_queue, qre_textbrowser_preview_queue + count,
		         (size_t)qre_textbrowser_preview_queue_count * sizeof (qre_textbrowser_preview_queue[0]));

	qre_textbrowser_preview_job = job;
	qre_textbrowser_preview_task = Task_AllocateAssignFuncAndSubmit (QRE_TexturePreviewWorker, &job, sizeof (job));
}

static void QRE_TexturePreviewPump (void)
{
	qre_textbrowser_preview_job_t *job;
	int                            i, uploaded = 0;

	if (qre_textbrowser_preview_task != INVALID_TASK_HANDLE)
	{
		if (!qre_textbrowser_preview_job ||
		    !Atomic_LoadUInt32 (&qre_textbrowser_preview_job->done))
			return;
		Task_Join (qre_textbrowser_preview_task, SDL_MUTEX_MAXWAIT);
		qre_textbrowser_preview_task = INVALID_TASK_HANDLE;
	}

	job = qre_textbrowser_preview_job;
	if (!job)
	{
		QRE_TexturePreviewSubmit ();
		return;
	}

	for (i = 0; i < job->count && uploaded < 4; i++)
	{
		qre_textbrowser_preview_result_t *result = &job->results[i];

		if (!result->ready)
			continue;

		result->ready = false;

		if (job->epoch != qre_textbrowser_preview_epoch || !qre.texture_browser_open)
		{
			if (result->thumb)
			{
				Mem_Free (result->thumb);
				result->thumb = NULL;
			}
			continue;
		}

		if (!result->thumb)
		{
			if (result->request.item >= 0 && result->request.item < qre_textbrowser_count)
				qre_textbrowser_preview_state[result->request.item] = 2;
			continue;
		}

		if (result->thumb)
		{
			qre_texpreview_t *slot = QRE_TexturePreviewTakeSlot (result->request.key);

			if (!slot || slot->mat != QR_NO_MATERIAL)
			{
				Mem_Free (result->thumb);
				result->thumb = NULL;
				if (result->request.item >= 0 && result->request.item < qre_textbrowser_count)
					qre_textbrowser_preview_state[result->request.item] =
						(slot && slot->mat != QR_NO_MATERIAL) ? 1 : 0;
			}
			else
			{
				QrMaterialCreateInfo info;
				QrMaterial          mat = QR_NO_MATERIAL;

				memset (&info, 0, sizeof (info));
				info.size.width = QRE_TEXPREVIEW_SIZE;
				info.size.height = QRE_TEXPREVIEW_SIZE;
				info.textures.pDataAlbedoAlpha = result->thumb;
				info.filter = QR_SAMPLER_FILTER_LINEAR;
				info.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				info.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

				if (qrCreateMaterial (vulkan_globals.instance, &info, &mat) == QR_SUCCESS)
				{
					slot->mat = mat;
					slot->pixels = result->thumb;
					slot->w = QRE_TEXPREVIEW_SIZE;
					slot->h = QRE_TEXPREVIEW_SIZE;
					slot->item = result->request.item;
					slot->last_frame = (unsigned)host_framecount;
					slot->request_id = result->request.request_id;
					result->thumb = NULL;
				}
				else
				{
					Mem_Free (result->thumb);
					result->thumb = NULL;
					if (result->request.item >= 0 && result->request.item < qre_textbrowser_count)
						qre_textbrowser_preview_state[result->request.item] = 2;
				}
			}
			uploaded++;
		}
	}

	for (i = 0; i < job->count; i++)
	{
		if (job->results[i].ready || job->results[i].thumb)
			return;
	}

	Mem_Free (job);
	qre_textbrowser_preview_job = NULL;
	QRE_TexturePreviewSubmit ();
}

static int64_t QRE_TexturePreviewFor (int index, int *out_width, int *out_height, void *userdata)
{
	char             key[QRE_TEXPREVIEW_KEY];
	qre_texpreview_t *slot;
	qre_textbrowser_preview_request_t request;
	const qboolean    allow_request = (userdata != NULL) ? true : false;

	if (index < 0 || index >= qre_textbrowser_count)
		return 0;

	QRE_TexturePreviewKey (index, key, sizeof (key));
	slot = QRE_TexturePreviewFindSlot (key);
	if (slot)
	{
		qre_textbrowser_preview_state[index] = 1;
		if (allow_request)
			slot->last_frame = (unsigned)host_framecount;
		if (out_width)
			*out_width = slot->w;
		if (out_height)
			*out_height = slot->h;
		return (int64_t)slot->mat;
	}

	if (qre_textbrowser_preview_state[index] == 2)
		return 0;
	if (qre_textbrowser_preview_state[index] == 1 || QRE_TexturePreviewQueued (key))
	{
		qre_textbrowser_preview_state[index] = 1;
		return -1;
	}
	if (!allow_request)
		return 0;
	if (qre_textbrowser_preview_queue_count >= QRE_TEXPREVIEW_MAX)
		return -1;
	if (!QRE_TexturePreviewMakeRequest (index, &request))
	{
		qre_textbrowser_preview_state[index] = 2;
		return 0;
	}

	request.request_id = ++qre_textbrowser_preview_request_id;
	if (!request.request_id)
		request.request_id = ++qre_textbrowser_preview_request_id;
	qre_textbrowser_preview_queue[qre_textbrowser_preview_queue_count++] = request;
	qre_textbrowser_preview_state[index] = 1;
	return -1;
}

static int QRE_CompareTexEntries (const void *a, const void *b)
{
	const qre_texentry_t *ea = (const qre_texentry_t *) a;
	const qre_texentry_t *eb = (const qre_texentry_t *) b;

	return q_strcasecmp (ea->base, eb->base);
}

// Opens a texture by name the way a pick in the world does: the same normalisation, the same
// group of materials and the same frame start, with the world pick left empty (nothing points at
// it).
static void QRE_OpenTexture (const char *texname)
{
	char  name[MAX_QPATH];
	char *dot;

	RT_MAT_NormalizeName (texname, name, sizeof (name));
	dot = strrchr (name, '.');
	if (dot && !strchr (dot, ':'))
		*dot = '\0';

	qre.pick_model = NULL;
	qre.pick_surf = NULL;
	qre.pick_ent = NULL;
	qre.pick_glt = NULL;
	qre.hover_model = NULL;
	qre.hover_surf = NULL;
	qre.hover_ent = NULL;
	qre.hover_glt = NULL;

	q_strlcpy (qre.pick_name, name, sizeof (qre.pick_name));

	QRE_ResolveGroup (name);
	QRE_FramePickInit ();

	{
		const int digit = QRE_FrameDigit (name);

		if (digit >= 0)
			qre.frame_tex = digit;
	}

	QRE_Notify ("%s: %d material(s) in the group", name, qre.group_count);
}

// The Materials tab's picker: every texture the engine has in one searchable list, its frame
// sets (a model's skins, a ring's frames) grouped into one entry each, so a texture nothing in
// the level points at can be opened without hunting for a surface that uses it.
static void QRE_MatTexturePicker (void)
{
	static char names[QRE_TEXLIST_MAX][MAX_QPATH];

	const char  *items[QRE_TEXLIST_MAX];
	char         pick_base[MAX_QPATH];
	unsigned int revision = TexMgr_TextureListRevision ();
	int          i, count, choice = -1;

	if (revision != qre_texlist_revision)
	{
		int groups = 0;

		qre_texlist_revision = revision;

		count = TexMgr_CollectTextureNames (names, QRE_TEXLIST_MAX);

		for (i = 0; i < count; i++)
		{
			const int digit = QRE_FrameDigit (names[i]);

			QRE_GroupBaseOf (names[i], qre_texentries[i].base, sizeof (qre_texentries[i].base));
			q_strlcpy (qre_texentries[i].open_name, names[i], sizeof (qre_texentries[i].open_name));
			qre_texentries[i].frames = (digit >= 0) ? 1 : 0;
		}

		if (count > 1)
			qsort (qre_texentries, count, sizeof (qre_texentries[0]), QRE_CompareTexEntries);

		for (i = 0; i < count; i++)
		{
			qre_texentry_t *e = &qre_texentries[i];

			if (groups > 0 && !q_strcasecmp (qre_texentries[groups - 1].base, e->base))
			{
				qre_texentry_t *prev = &qre_texentries[groups - 1];
				const int       digit = QRE_FrameDigit (e->open_name);
				const int       cur = QRE_FrameDigit (prev->open_name);

				prev->frames += e->frames;
				if (digit >= 0 && (cur < 0 || digit < cur))
					q_strlcpy (prev->open_name, e->open_name, sizeof (prev->open_name));
			}
			else
			{
				if (groups != i)
					qre_texentries[groups] = *e;
				groups++;
			}
		}

		qre_texlist_count = groups;

		for (i = 0; i < qre_texlist_count; i++)
		{
			if (qre_texentries[i].frames > 0)
				q_snprintf (qre_texlabels[i], sizeof (qre_texlabels[i]), "%s (%d)",
				            qre_texentries[i].base, qre_texentries[i].frames);
			else
				q_strlcpy (qre_texlabels[i], qre_texentries[i].base, sizeof (qre_texlabels[i]));
		}
	}

	count = qre_texlist_count;

	QRE_GroupBaseOf (qre.pick_name, pick_base, sizeof (pick_base));

	for (i = 0; i < count; i++)
	{
		items[i] = qre_texlabels[i];

		if (!q_strcasecmp (qre_texentries[i].base, pick_base))
			choice = i;
	}

	if (QR_GUI_ComboFiltered ("Material", &choice, items, count,
	                          "Every texture the engine has, its frames grouped; the search finds one by name. Choosing one opens its materials like a pick in the world.") &&
	    choice >= 0 && choice < count)
		QRE_OpenTexture (qre_texentries[choice].open_name);

	QR_GUI_Spacing ();
}

static void QRE_MatEntitiesTab (void)
{
	int i;

	if (!qre.entity_list_built)
		QRE_BuildEntityLists ();

	QR_GUI_LabelDim ("Entity materials are saved for the whole mod.");
	QR_GUI_Spacing ();

	QR_GUI_SectionHeader ("Weapons");
	QR_GUI_Separator ();

	if (qre.entity_weapon_count == 0)
		QR_GUI_LabelDim ("no weapon view model in this level");
	else
	{
		static char labels[QRE_ENTITY_MAX][MAX_QPATH];
		const char *items[QRE_ENTITY_MAX];
		int         choice = -1;

		for (i = 0; i < qre.entity_weapon_count; i++)
		{
			qmodel_t *m = qre.entity_weapons[i];

			if (m == cl.viewent.model)
				q_snprintf (labels[i], sizeof (labels[i]), "%s (held)", COM_SkipPath (m->name));
			else
				q_strlcpy (labels[i], COM_SkipPath (m->name), sizeof (labels[i]));

			items[i] = labels[i];

			if (qre.entity_sel_model == m)
				choice = i;
		}

		if (QR_GUI_ComboFiltered ("model", &choice, items, qre.entity_weapon_count,
		                          "The model whose materials are edited; the search finds one by name.") &&
		    choice >= 0 && choice < qre.entity_weapon_count)
			QRE_SelectEntityModel (qre.entity_weapons[choice]);
	}

	if (qre.entity_preview_model != NULL && qre.entity_anim_count > 0)
	{
		const char *names[QRE_ANIM_MAX];
		int         anim, frame, span;

		for (i = 0; i < qre.entity_anim_count; i++)
			names[i] = qre.entity_anims[i].name;

		QR_GUI_Spacing ();

		anim = qre.entity_anim;
		if (QR_GUI_Combo ("animation", &anim, (const char *const *) names, qre.entity_anim_count,
		                  "The weapon animation the preview plays.") &&
		    anim >= 0 && anim < qre.entity_anim_count)
		{
			qre.entity_anim = anim;
			qre.entity_frame = qre.entity_anims[anim].first;
		}

		span = qre.entity_anims[qre.entity_anim].last - qre.entity_anims[qre.entity_anim].first;
		frame = qre.entity_frame - qre.entity_anims[qre.entity_anim].first;
		if (QR_GUI_SliderInt ("frame", &frame, 0, span, "The animation frame the preview shows."))
		{
			if (frame < 0)
				frame = 0;
			if (frame > span)
				frame = span;

			qre.entity_frame = qre.entity_anims[qre.entity_anim].first + frame;
		}

		{
			int fg;

			for (fg = 0; fg < qre.group_count; fg++)
			{
				if (QRE_FrameDigit (qre.group[fg]->name) == qre.entity_frame)
					break;
			}

			if (fg < qre.group_count)
				qre.frame_tex = qre.entity_frame;
		}
	}
}

// The frame blocks of a model's texture frames: Copy takes one frame's settings
// and Paste puts them into another, so a model whose frames differ in one
// setting does not have to be authored frame by frame.
static void QRE_CopyFrame (int g)
{
	qre.mat_clip = *qre.group[g];
	qre.mat_clip_valid = true;
	QRE_Notify ("%s: settings copied; Paste appears on every frame", qre.group[g]->name);
}

static void QRE_PasteFrame (int g)
{
	rt_material_t *m;
	char           name[MAX_QPATH];
	qboolean       valid;

	if (!qre.mat_clip_valid)
		return;

	QRE_EnsureLive (g);
	m = qre.group[g];

	// the frame keeps its own name (and its place in the list), everything else
	// comes from the copied one
	q_strlcpy (name, m->name, sizeof (name));
	valid = m->valid;
	*m = qre.mat_clip;
	q_strlcpy (m->name, name, sizeof (m->name));
	m->valid = valid;

	QRE_MarkDirtyFull (m);
	QRE_Notify ("settings pasted into %s", m->name);
}

// The frame slider above a model's or a texture's frames: it picks the frame*
// block the panel edits, and shows that frame on the picked entity in the world
// when the open group belongs to one (the editor sets the entity's skin every
// frame, see QRE_EditorFrame), so a frame is worked on where the model stands.
static void QRE_FrameControls (qboolean draw)
{
	const qboolean sprite  = (qre.pick_model && qre.pick_model->type == mod_sprite) ? true : false;
	const qboolean texture = (qre.pick_model == NULL || qre.pick_model->type == mod_brush) ? true : false;
	int            i, frame;
	int            lo = -1, hi = -1;

	for (i = 0; i < qre.group_count; i++)
	{
		const int digit = QRE_FrameDigit (qre.group[i]->name);

		if (digit < 0)
			continue;
		if (lo < 0 || digit < lo)
			lo = digit;
		if (hi < 0 || digit > hi)
			hi = digit;
	}

	if (lo < 0)
		return;

	if (qre.frame_tex < lo || qre.frame_tex > hi)
		qre.frame_tex = lo;

	if (!draw)
		return;

	if (texture)
		QR_GUI_LabelDim ("the frames of this texture: the one below is shown and edited");
	else
		QR_GUI_LabelDim (sprite
		                     ? "the frames of this sprite: the one below is shown and edited"
		                     : "the texture frames of this model: the one below is shown and edited");
	QR_GUI_Spacing ();

	frame = qre.frame_tex;
	if (QR_GUI_SliderInt ("frame", &frame, lo, hi,
	                      texture
	                          ? "The texture's frame the section below edits."
	                          : (sprite
	                                 ? "The sprite frame the entity shows and the section below edits."
	                                 : "The model's texture frame: the entity shows it and the section below edits it.")))
		qre.frame_tex = CLAMP (lo, frame, hi);
}

static void QRE_DrawMaterialTextureInfo (void)
{
	const gltexture_t   *glt = qre.pick_glt;
	const rt_material_t *m = qre.group_count > 0 ? qre.group[0] : NULL;
	char buf[512];

	if (!glt)
		return;

	q_snprintf (buf, sizeof (buf), "material texture: %s -- %u x %u px; overlays and masks are baked at this size",
	            glt->name, glt->width, glt->height);
	QR_GUI_LabelDim (buf);
	if (m)
	{
		q_snprintf (buf, sizeof (buf), "maps: base %s | normals %s | emissive %s | overlay %s | gloss %s",
		            m->filename_base[0] ? m->filename_base : "-",
		            m->filename_normals[0] ? m->filename_normals : "-",
		            m->filename_emissive[0] ? m->filename_emissive : "-",
		            m->filename_overlay[0] ? m->filename_overlay : "-",
		            m->filename_gloss[0] ? m->filename_gloss : "-");
		QR_GUI_LabelDim (buf);
		q_snprintf (buf, sizeof (buf), "uv: scale %.2f x %.2f  offset %.2f, %.2f",
		            m->texture_scale_u, m->texture_scale_v, m->texture_offset_u, m->texture_offset_v);
		QR_GUI_LabelDim (buf);
	}
	QR_GUI_Spacing ();
}

static void QRE_BuildPanelGUI (void)
{
	int      panel_w = glwidth / 4; // a quarter of the screen wide, as asked
	int      g;

	// Below this the fixed label column and the browse and reset buttons stop
	// fitting: a quarter of a small window is not worth an unusable panel.
	if (panel_w < 352)
		panel_w = 352;

	QR_GUI_BeginPanel ("qr_material_editor", glwidth - panel_w, 0, panel_w, glheight);

	QR_GUI_Label ("MATERIAL EDITOR");

	if (qre.pick_glt)
	{
		char buf[MAX_QPATH + 16];

		q_snprintf (buf, sizeof (buf), qre.pick_surf ? "face: %s" : "model: %s",
		            qre.pick_name[0] ? qre.pick_name : qre.pick_glt->name);
		QR_GUI_LabelDim (buf);
	}
	QR_GUI_Spacing ();

	{
		static const char *const tabs[] = { "Materials", "Entities", "System" };
		int reset = 0;

		QR_GUI_Tabs ("material_tabs", tabs, (int)countof (tabs), &qre.mat_tab, &reset);
		if (reset)
			qre.reset_prompt = true;
		QR_GUI_Spacing ();
	}

	{
		const int inst = (qre.mat_tab == 1) ? 1 : 0;

		if (qre_instance_cur != inst)
			QRE_InstanceSwitch (inst);
	}

	QRE_PanelActionRow (QRE_RequestExit);

	if (qre.mat_tab != 2)
		QRE_DrawMaterialTextureInfo ();

	if (qre.mat_tab == 2)
	{
		QRE_MatSystemTab ();
		QR_GUI_EndScroll ();
		QR_GUI_EndPanel ();
		return;
	}

	if (qre.mat_tab == 0)
	{
		QRE_MatTexturePicker ();
		QRE_DrawLightShaftGlobalSection (true);
	}
	else if (qre.mat_tab == 1)
		QRE_MatEntitiesTab ();

	if (QRE_FrameGroup () || QRE_GroupHasFrames ())
	{
		int frame_g = -1;

		// one section edits the frame the slider picked, under a plain header:
		// the frame* names are the model's or sprite's frames and the slider is
		// what chooses between them (and what the entity shows)
		QRE_FrameControls ((qre.mat_tab == 0) ? true : false);

		for (g = 0; g < qre.group_count; g++)
		{
			if (qre.frame_tex >= 0 && QRE_FrameDigit (qre.group[g]->name) == qre.frame_tex)
			{
				frame_g = g;
				break;
			}
		}

		if (frame_g < 0)
		{
			QR_GUI_LabelDim (va ("this %s has no frame %d",
			                     (qre.pick_model == NULL || qre.pick_model->type == mod_brush) ? "texture"
			                     : (qre.pick_model->type == mod_sprite) ? "sprite"
			                                                            : "model",
			                     qre.frame_tex));
		}
		else
		{
			int actions;

			QR_GUI_PushID (qre.group[frame_g]->name);
			QR_GUI_Separator ();
			actions = QR_GUI_HeaderFrameActions (qre.group[frame_g]->name, qre.mat_clip_valid ? 1 : 0,
			                                     "Copy this frame's settings to paste into another frame.",
			                                     "Paste the copied settings into this frame.");

			if (actions & 1)
				QRE_CopyFrame (frame_g);
			if (actions & 2)
				QRE_PasteFrame (frame_g);

			QRE_ParamWidgets (frame_g);
			QR_GUI_PopID ();
		}

		// a group entry with no frame digit (a ring's base material) keeps its
		// own section below the shown frame, and so does a frame that shares the
		// shown one's digit: the slider reaches only the first of them
		for (g = 0; g < qre.group_count; g++)
		{
			const int digit = QRE_FrameDigit (qre.group[g]->name);

			if (digit >= 0 && (digit != qre.frame_tex || g == frame_g))
				continue;

			QR_GUI_PushID (qre.group[g]->name);
			if (QR_GUI_Section (qre.group[g]->name, 1))
				QRE_ParamWidgets (g);
			QR_GUI_PopID ();
		}
	}
	else if (qre.group_count == 1)
	{
		int actions;

		QR_GUI_PushID (qre.group[0]->name);
		QR_GUI_Separator ();
		actions = QR_GUI_HeaderFrameActions (qre.group[0]->name, qre.mat_clip_valid ? 1 : 0,
		                                     "Copy this material's settings to paste into another material.",
		                                     "Paste the copied settings into this material.");

		if (actions & 1)
			QRE_CopyFrame (0);
		if (actions & 2)
			QRE_PasteFrame (0);

		QRE_ParamWidgets (0);
		QR_GUI_PopID ();
	}
	else
	{
		for (g = 0; g < qre.group_count; g++)
		{
			// the animation frames share their parameter names, so every section
			// needs its own ID scope, or their widgets collide
			QR_GUI_PushID (qre.group[g]->name);
			if (QR_GUI_Section (qre.group[g]->name, 1))
				QRE_ParamWidgets (g);
			QR_GUI_PopID ();
		}
	}

	QR_GUI_EndScroll ();
	QR_GUI_EndPanel ();
}

// ---------------------------------------------------------------------------
// The light editor's entries: fields, their originals, and the group
// ---------------------------------------------------------------------------

enum
{
	QRE_LIGHT_F_RADIUS = 0,
	QRE_LIGHT_F_INTENSITY,
	QRE_LIGHT_F_OFFSET,
	QRE_LIGHT_F_OFFSET_X,
	QRE_LIGHT_F_OFFSET_Y,
	QRE_LIGHT_F_OFFSET_Z,
	QRE_LIGHT_F_COLOR,
	QRE_LIGHT_F_STYLE,
	QRE_LIGHT_F_SPOT,
	QRE_LIGHT_F_DIR,
	QRE_LIGHT_F_ANGLE,
	QRE_LIGHT_F_FRAST,
};

// One authored field of rt_light_t: the value, its "authored" flag and the
// panel's field id. Every path that treats a field as a whole (copy the group's
// values in, leave the group, reset to the original, notice a change) walks this
// table instead of repeating the field list, so a new field is wired once and
// the copies cannot drift apart.
typedef struct
{
	int      field;         // the QRE_LIGHT_F_* id the panel addresses it by
	size_t   has_offset;    // offsetof of the has_* flag, (size_t)-1 without one
	size_t   value_offset;  // offsetof of the value (or the first of its channels)
	size_t   value_size;    // sizeof the value
	qboolean clear_value;   // an absent original clears the value too (not only the flag)
} qre_light_field_t;

#define QRE_LF_ROW(field, has, value, clear) \
	{ field, offsetof (rt_light_t, has), offsetof (rt_light_t, value), sizeof (((rt_light_t *)0)->value), clear }
#define QRE_LF_ROW_NOHAS(field, value) \
	{ field, (size_t)-1, offsetof (rt_light_t, value), sizeof (((rt_light_t *)0)->value), false }

static const qre_light_field_t qre_light_fields[] = {
	QRE_LF_ROW (QRE_LIGHT_F_RADIUS, has_radius, radius, false),
	QRE_LF_ROW (QRE_LIGHT_F_INTENSITY, has_intensity, intensity, false),
	QRE_LF_ROW (QRE_LIGHT_F_OFFSET, has_offset, offset, true),
	QRE_LF_ROW (QRE_LIGHT_F_COLOR, has_color, color, false),
	QRE_LF_ROW_NOHAS (QRE_LIGHT_F_FRAST, force_rasterize),
	QRE_LF_ROW (QRE_LIGHT_F_STYLE, has_style, style, false),
	QRE_LF_ROW (QRE_LIGHT_F_SPOT, has_spot, spot, true),
	QRE_LF_ROW (QRE_LIGHT_F_DIR, has_dir, dir, true),
	// the cone's two floats are adjacent: one block copy covers them
	{ QRE_LIGHT_F_ANGLE, offsetof (rt_light_t, has_angles), offsetof (rt_light_t, angle_inner),
	  2 * sizeof (float), true },
};

static const qre_light_field_t *QRE_LightFieldFind (int field)
{
	int i;

	for (i = 0; i < (int)countof (qre_light_fields); i++)
	{
		if (qre_light_fields[i].field == field)
			return &qre_light_fields[i];
	}

	return NULL;
}

// Whether the field is authored on this light (a field without a flag counts as
// authored: force_rasterize is its own value).
static qboolean QRE_LightFieldAuthored (const rt_light_t *l, const qre_light_field_t *f)
{
	if (f->has_offset == (size_t)-1)
	{
		// a field without an authored flag (force_rasterize): its own value
		// decides, so an original that lacks the field only counts as
		// different when the light actually has it on
		return (*(const qboolean *)((const char *)l + f->value_offset) != 0) ? true : false;
	}

	return (*(const qboolean *)((const char *)l + f->has_offset) != 0) ? true : false;
}

static const char *QRE_LightFieldValue (const rt_light_t *l, const qre_light_field_t *f)
{
	return (const char *)l + f->value_offset;
}

// Copies every field of src into dst, flags included: what joining a group and
// leaving one both do.
static void QRE_LightCopyFields (rt_light_t *dst, const rt_light_t *src)
{
	int i;

	for (i = 0; i < (int)countof (qre_light_fields); i++)
	{
		const qre_light_field_t *f = &qre_light_fields[i];

		if (f->has_offset != (size_t)-1)
			*(qboolean *)((char *)dst + f->has_offset) = *(const qboolean *)((const char *)src + f->has_offset);
		memcpy ((char *)dst + f->value_offset, QRE_LightFieldValue (src, f), f->value_size);
	}
}

// The state the entry had when the editor started (NULL when it had none).
static const rt_light_t *QRE_LightOriginal (const char *name)
{
	int i;

	for (i = 0; i < qre.snap_light_count; i++)
	{
		if (qre.snap_lights[i].valid && !strcmp (qre.snap_lights[i].name, name))
			return &qre.snap_lights[i];
	}
	return NULL;
}

static void QRE_NormalizeLightName (const char *name, char *out, size_t outsize)
{
	char  buf[RT_LIGHT_NAME_MAX];
	char *hash;
	char *dot;

	q_strlcpy (buf, name ? name : "", sizeof (buf));
	hash = strchr (buf, '#');
	if (hash)
		*hash = '\0';

	RT_MAT_NormalizeName (buf, out, outsize);
	dot = strrchr (out, '.');
	if (dot && !strchr (dot, ':'))
		*dot = '\0';

	if (hash)
	{
		size_t len = strlen (out);

		if (len + 1 < outsize)
			q_snprintf (out + len, outsize - len, "#%s", hash + 1);
	}
}

static void QRE_LightGroupBaseOf (const char *name, char *out, size_t outsize)
{
	char norm[RT_LIGHT_NAME_MAX];

	QRE_NormalizeLightName (name, norm, sizeof (norm));
	RT_MAT_GroupBaseOf (norm, out, outsize);
}

// One field of one entry.
static void QRE_LightApply (rt_light_t *l, int field, float v0, float v1, float v2, qboolean b)
{
	switch (field)
	{
	case QRE_LIGHT_F_RADIUS:    l->radius = v0; l->has_radius = true; break;
	case QRE_LIGHT_F_INTENSITY: l->intensity = v0; l->has_intensity = true; break;
	case QRE_LIGHT_F_OFFSET:
		l->offset[0] = v0; l->offset[1] = v1; l->offset[2] = v2;
		l->has_offset = true;
		break;
	case QRE_LIGHT_F_OFFSET_X:
		if (!l->has_offset)
			VectorCopy (vec3_origin, l->offset);
		l->offset[0] = v0;
		l->has_offset = true;
		break;
	case QRE_LIGHT_F_OFFSET_Y:
		if (!l->has_offset)
			VectorCopy (vec3_origin, l->offset);
		l->offset[1] = v0;
		l->has_offset = true;
		break;
	case QRE_LIGHT_F_OFFSET_Z:
		if (!l->has_offset)
			VectorCopy (vec3_origin, l->offset);
		l->offset[2] = v0;
		l->has_offset = true;
		break;
	case QRE_LIGHT_F_COLOR:
		if (v0 < 0.0f)
		{
			l->has_color = false; // the color is switched off
		}
		else
		{
			l->color[0] = v0; l->color[1] = v1; l->color[2] = v2;
			l->has_color = true;
		}
		break;
	case QRE_LIGHT_F_FRAST:     l->force_rasterize = b; break;
	case QRE_LIGHT_F_SPOT:      l->spot = b; l->has_spot = true; break;
	case QRE_LIGHT_F_DIR:       l->dir[0] = v0; l->dir[1] = v1; l->dir[2] = v2; l->has_dir = true; break;
	case QRE_LIGHT_F_ANGLE:
		l->angle_inner = q_min (v0, v1);
		l->angle_outer = q_max (v0, v1);
		l->has_angles = true;
		break;
	case QRE_LIGHT_F_STYLE:
		l->style = (int)v0;
		l->has_style = (v0 >= 0.0f);
		Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
		break;
	default: break;
	}
	QRE_TouchLight (l->name);
}

// The field of the entry as the editor started with it (the has_ flag too).
static void QRE_LightApplyOriginal (rt_light_t *l, const rt_light_t *orig, int field)
{
	const qre_light_field_t *f = QRE_LightFieldFind (field);
	qboolean                 *has;
	char                     *value;

	if (!f)
	{
		QRE_TouchLight (l->name);
		return;
	}

	has = (f->has_offset == (size_t)-1) ? NULL : (qboolean *)((char *)l + f->has_offset);
	value = (char *)l + f->value_offset;

	if (!orig)
	{
		// the light had no entry: the field goes back to "not authored"
		if (has)
		{
			*has = false;
			if (f->clear_value)
				memset (value, 0, f->value_size);
		}
		else
		{
			memset (value, 0, f->value_size);
		}
	}
	else
	{
		if (has)
			*has = (*(const qboolean *)((const char *)orig + f->has_offset) != 0) ? true : false;
		if (has && !*has && f->clear_value)
			memset (value, 0, f->value_size);
		else
			memcpy (value, QRE_LightFieldValue (orig, f), f->value_size);
	}

	if (field == QRE_LIGHT_F_STYLE)
		Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
	QRE_TouchLight (l->name);
}

// A light that follows its group writes an edit to every light of the same
// group (the emitter's model, e.g. progs/flame.mdl) that also follows it --
// in the file's list and among the lights of the frame, whose entries a group
// edit creates when they are missing. A light with the flag off is its own.
static void QRE_LightApplyToGroup (const char *source_name, int field, float v0, float v1, float v2, qboolean b)
{
	char group[RT_LIGHT_NAME_MAX];
	char g2[RT_LIGHT_NAME_MAX];
	int  count = 0, i;

	QRE_LightGroupBaseOf (source_name, group, sizeof (group));

	{
		rt_light_t *list = RT_LIGHT_List (&count);

		for (i = 0; i < count; i++)
		{
			if (!list[i].valid || !list[i].group_edit)
				continue;
			QRE_LightGroupBaseOf (list[i].name, g2, sizeof (g2));
			if (!strcmp (g2, group))
				QRE_LightApply (&list[i], field, v0, v1, v2, b);
		}
	}

	{
		const rt_tracked_light_t *lights = RT_TRACK_Lights (&count);

		for (i = 0; i < count; i++)
		{
			rt_light_t *l;

			if (!lights[i].ready || !lights[i].name[0])
				continue;
			QRE_LightGroupBaseOf (lights[i].name, g2, sizeof (g2));
			if (strcmp (g2, group))
				continue;

			l = RT_LIGHT_Ensure (lights[i].name);
			if (l && l->group_edit)
				QRE_LightApply (l, field, v0, v1, v2, b);
		}
	}
}

// A light that follows its group resets the field for every follower: each one
// returns to the state the editor started with (its own snapshot entry, or "not
// authored" when it had none), so the group does not keep mixed values.
static void QRE_LightResetField (rt_light_t *self, int field)
{
	char group[RT_LIGHT_NAME_MAX];
	char g2[RT_LIGHT_NAME_MAX];
	int  count = 0, i;
	rt_light_t *list;

	if (!self->group_edit)
	{
		QRE_LightApplyOriginal (self, QRE_LightOriginal (self->name), field);
		return;
	}

	list = RT_LIGHT_List (&count);
	QRE_LightGroupBaseOf (self->name, group, sizeof (group));
	for (i = 0; i < count; i++)
	{
		if (!list[i].valid || !list[i].group_edit)
			continue;
		QRE_LightGroupBaseOf (list[i].name, g2, sizeof (g2));
		if (!strcmp (g2, group))
			QRE_LightApplyOriginal (&list[i], QRE_LightOriginal (list[i].name), field);
	}
}

// The radius and intensity a light of this kind uses when its field is not
// authored: a material light and a legacy dlight take the dlight settings, a
// map light entity its own.
static float QRE_LightDefaultRadius (int kind)
{
	extern cvar_t rt_elight_radius;

	return CVAR_TO_FLOAT (kind == RT_LIGHT_KIND_MAP ? rt_elight_radius : rt_dlight_radius);
}

static float QRE_LightDefaultIntensity (int kind)
{
	return (kind == RT_LIGHT_KIND_MAP) ? 1.0f : CVAR_TO_FLOAT (rt_dlight_intensity);
}

// The panel's one place to write a field: the group when the light follows it,
// the light itself otherwise.
static void QRE_LightWrite (rt_light_t *l, int field, float v0, float v1, float v2, qboolean b)
{
	if (l->group_edit)
		QRE_LightApplyToGroup (l->name, field, v0, v1, v2, b);
	else
		QRE_LightApply (l, field, v0, v1, v2, b);
}

static qboolean QRE_LightFieldChanged (const rt_light_t *l, const rt_light_t *orig, int field)
{
	const qre_light_field_t *f = QRE_LightFieldFind (field);
	const qboolean           has_l = (f != NULL) ? QRE_LightFieldAuthored (l, f) : false;
	const qboolean           has_o = (f != NULL && orig != NULL) ? QRE_LightFieldAuthored (orig, f) : false;

	if (!f)
		return false;

	if (has_l != has_o)
		return true;

	if (!has_l)
		return false;

	return memcmp (QRE_LightFieldValue (l, f), QRE_LightFieldValue (orig, f), f->value_size) != 0;
}

// A member of the same group that follows it: the source of the values a light
// joining the group takes.
static rt_light_t *QRE_LightGroupShared (const char *name, const rt_light_t *self)
{
	char group[RT_LIGHT_NAME_MAX];
	char g2[RT_LIGHT_NAME_MAX];
	int  count = 0, i;
	rt_light_t *list = RT_LIGHT_List (&count);

	QRE_LightGroupBaseOf (name, group, sizeof (group));
	for (i = 0; i < count; i++)
	{
		if (!list[i].valid || !list[i].group_edit || &list[i] == self)
			continue;
		if (!RT_LIGHT_HasFields (&list[i]))
			continue; // a member with nothing authored has no values to share
		QRE_LightGroupBaseOf (list[i].name, g2, sizeof (g2));
		if (!strcmp (g2, group))
			return &list[i];
	}
	return NULL;
}

static void QRE_LightJoinGroup (rt_light_t *l)
{
	rt_light_t *shared = QRE_LightGroupShared (l->name, l);

	if (shared)
	{
		QRE_LightCopyFields (l, shared);
	}
	l->group_edit = true;
	Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
	QRE_TouchLight (l->name);
}

static int QRE_LightFieldDiffers (const rt_light_t *l, const rt_light_t *self, int kind, int field)
{
	switch (field)
	{
	case QRE_LIGHT_F_RADIUS:
		return (l && l->has_radius ? l->radius : QRE_LightDefaultRadius (kind)) !=
		       (self->has_radius ? self->radius : QRE_LightDefaultRadius (kind));
	case QRE_LIGHT_F_INTENSITY:
		return (l && l->has_intensity ? l->intensity : QRE_LightDefaultIntensity (kind)) !=
		       (self->has_intensity ? self->intensity : QRE_LightDefaultIntensity (kind));
	case QRE_LIGHT_F_OFFSET:
	{
		int mask = 0, c;

		for (c = 0; c < 3; c++)
		{
			const float a = (l && l->has_offset) ? l->offset[c] : 0.0f;
			const float b = self->has_offset ? self->offset[c] : 0.0f;

			if (a != b)
				mask |= 1 << c;
		}
		return mask;
	}
	case QRE_LIGHT_F_COLOR:
	{
		const qboolean has = (l && l->has_color) ? true : false;

		if (has != self->has_color)
			return 1;
		if (has && (l->color[0] != self->color[0] || l->color[1] != self->color[1] || l->color[2] != self->color[2]))
			return 1;
		return 0;
	}
	case QRE_LIGHT_F_FRAST:
		return ((l && l->force_rasterize) ? true : false) != (self->force_rasterize ? true : false);
	case QRE_LIGHT_F_SPOT:
	{
		const qboolean has = (l && l->has_spot) ? true : false;

		if (has != self->has_spot)
			return 1;
		if (has && l->spot != self->spot)
			return 1;
		return 0;
	}
	case QRE_LIGHT_F_DIR:
	{
		const qboolean has = (l && l->has_dir) ? true : false;

		if (has != self->has_dir)
			return 1;
		if (has && memcmp (l->dir, self->dir, sizeof (l->dir)) != 0)
			return 1;
		return 0;
	}
	case QRE_LIGHT_F_ANGLE:
	{
		const qboolean has = (l && l->has_angles) ? true : false;

		if (has != self->has_angles)
			return 1;
		if (has && (l->angle_inner != self->angle_inner || l->angle_outer != self->angle_outer))
			return 1;
		return 0;
	}
	case QRE_LIGHT_F_STYLE:
	{
		const qboolean has = (l && l->has_style) ? true : false;

		if (has != self->has_style)
			return 1;
		if (has && l->style != self->style)
			return 1;
		return 0;
	}
	default:
		return 0;
	}
}

static int QRE_LightGroupMixedMask (const rt_light_t *self, int field)
{
	char        base[RT_LIGHT_NAME_MAX];
	char        g2[RT_LIGHT_NAME_MAX];
	int         count = 0, i, mask = 0;
	rt_light_t *list = RT_LIGHT_List (&count);
	const int   kind = qre.sel_light.kind;

	QRE_LightGroupBaseOf (self->name, base, sizeof (base));
	for (i = 0; i < count; i++)
	{
		const rt_light_t *l = &list[i];

		if (!l->valid || !l->group_edit || l == self)
			continue;
		QRE_LightGroupBaseOf (l->name, g2, sizeof (g2));
		if (strcmp (g2, base))
			continue;

		mask |= QRE_LightFieldDiffers (l, self, kind, field);
	}

	{
		const rt_tracked_light_t *tracked = RT_TRACK_Lights (&count);

		for (i = 0; i < count; i++)
		{
			char        norm[RT_LIGHT_NAME_MAX];
			rt_light_t *l;

			if (!tracked[i].ready || !tracked[i].name[0])
				continue;
			QRE_NormalizeLightName (tracked[i].name, norm, sizeof (norm));
			if (!strcmp (norm, self->name))
				continue;
			RT_MAT_GroupBaseOf (norm, g2, sizeof (g2));
			if (strcmp (g2, base))
				continue;

			l = RT_LIGHT_Find (tracked[i].name);
			if (l == self)
				continue;
			if (l && (!l->valid || !l->group_edit))
				continue;

			mask |= QRE_LightFieldDiffers (l, self, tracked[i].kind, field);
		}
	}

	return mask;
}

// The light editor's panel: the dlight of the picked emitter. Its fields live in
// qray.lights.yaml (radius, intensity, offset); an emitter without an entry
// shows the global defaults, and authoring a value creates one.
// ---------------------------------------------------------------------------
// The global tab of the light editor: the sky, its clouds and the sun. These
// are engine cvars (the colors are cvars behind a console command, as the rest
// of the renderer uses them), so an edit takes effect at once and is archived
// in the config; Apply and Cancel do not own them.
// ---------------------------------------------------------------------------

enum
{
	QRE_G_BOOL,
	QRE_G_FLOAT,
	QRE_G_INT,
	QRE_G_COLOR,
	QRE_G_BUTTON, // a press sets the cvar in `action` (the row name is its caption)
};

enum
{
	QRE_COND_NONE = 0,
	QRE_COND_PHYSICAL_SKY,
};

// One row: the cvar, its kind and the range of its slider. A section name opens
// a group; the rows under it belong to it until the next name. A button row
// carries its caption in `name` and the cvar it writes in `action`.
typedef struct
{
	const char *section;
	const char *name;
	int         type;
	float       min, max;
	const char *tip;
	const char *action;
	const char *show_when;
	int         cond;
	const char *label; // the caption a row shows instead of its cvar name
} qre_global_t;

static const qre_global_t qre_globals[] = {
	{ "Global", "rt_model_lights",  QRE_G_BOOL,  0, 0,
	  "Light a monster or another character model from its emissive geometry (DTAL) instead of its generated dlight; the limits in the material editor's DTAL (models) section still bound what qualifies. The level's own light models answer to the switch below instead. With this off the is_light surface keeps its glow and only the cast light falls back to a dlight.",
	  NULL, NULL, QRE_COND_NONE, "DTAL models" },
	{ NULL, "rt_level_lights",      QRE_G_BOOL,  0, 0,
	  "Light the models named in rt_level_light_models -- the torches, the flames and the flying lights of the level -- from their emissive geometry instead of their generated dlight. With this off they keep their dlights, which are held to the reach of a moving light (rt_light_reach_dynamic); with it on their lights are rebuilt as they move, and the rooms they cross pay for it in their light lists.",
	  NULL, NULL, QRE_COND_NONE, "DTAL level lights" },
	{ "Global", "rt_brightness",    QRE_G_FLOAT, 0, 3,
	  "The brightness of the whole ray-traced image." },
	{ NULL,  "rt_globallight",      QRE_G_COLOR, 0, 0,
	  "The color every light starts from, before its own color and the light tint are applied." },

	{ "Sky", "rt_sky",              QRE_G_FLOAT, 0, 8,
	  "Intensity of the sky; the classic sky texture is scaled by it." },
	{ NULL,  "rt_sky_brightness",   QRE_G_FLOAT, 0, 10,
	  "Brightness of the procedural sky." },
	{ NULL,  "rt_sky_light_mult",   QRE_G_FLOAT, 0, 8,
	  "How much light the sky casts on the level, separate from how bright the sky is drawn (rt_sky_brightness)." },
	{ NULL,  "rt_sky_color",        QRE_G_COLOR, 0, 0,
	  "Atmosphere scattering tint color and emitted sky light tint." },
	{ NULL,  "rt_sky_atmosphere_density", QRE_G_FLOAT, 0, 4,
	  "Rayleigh/ozone atmosphere optical thickness (0 gives a dark space backdrop).", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_mie",          QRE_G_FLOAT, 0, 4,
	  "Aerosol haze and solar aureole strength.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_ozone",        QRE_G_FLOAT, 0, 4,
	  "Chappuis ozone band separating twilight crimson-orange from blue zenith.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_ambient_lod",  QRE_G_INT,   0, 10,
	  "Mip level the ambient sky light is read from: lower is more directional, 10 a flat wash." },
	{ NULL,  "rt_sky_nee",          QRE_G_BOOL,  0, 0,
	  "Sample the sky as an explicit light source." },
	{ NULL,  "rt_physical_sky",     QRE_G_BOOL,  0, 0,
	  "1 draws the procedural sky (with Rayleigh/Mie atmosphere, clouds, sun, moon and stars); 0 draws the classic sky texture." },

	{ "Time of Day", "rt_sky_time_enable", QRE_G_BOOL, 0, 0,
	  "Compute sun, moon and star rotation from 24-hour time of day and automatically enable directional sky sunlight.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_time",         QRE_G_FLOAT, 0, 24,
	  "Time of day in hours (0 midnight, 6 dawn, 12 noon, 18 sunset).", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_time_speed",   QRE_G_FLOAT, 0, 60,
	  "Day-night progression speed in hours per real minute (0 pauses).", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_latitude",     QRE_G_FLOAT, -80, 80,
	  "Observer latitude in degrees, tilting the solar/lunar arc.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_azimuth",      QRE_G_FLOAT, -180, 180,
	  "Compass azimuth offset for sunrise and sunset.", NULL, NULL, QRE_COND_PHYSICAL_SKY },

	{ "Moon & Stars", "rt_sky_stars_enable", QRE_G_BOOL, 0, 0,
	  "Enable the 3-tier procedural night starfield.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_stars_density", QRE_G_FLOAT, 0, 4,
	  "Count and spatial density of stars across all three magnitude tiers.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_stars",        QRE_G_FLOAT, 0, 5,
	  "Brightness of night stars and bright-star optical halos.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_moon",         QRE_G_FLOAT, 0, 4,
	  "Brightness of the moon disc and night cloud lighting.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_moon_color",   QRE_G_COLOR, 0, 0,
	  "Tint color of the moon disc and moonlight.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_moon_size",    QRE_G_FLOAT, 0, 10,
	  "Moon disc angular size multiplier.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_moon_phase",   QRE_G_FLOAT, -1, 1,
	  "Moon illumination phase (0 new, 0.5 half, 1 full, < 0 auto from sun angle).", NULL, NULL, QRE_COND_PHYSICAL_SKY },

	{ "Clouds", "rt_sky_clouds",        QRE_G_BOOL,  0, 0,
	  "Draw the volumetric clouds.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_color",     QRE_G_COLOR, 0, 0,
	  "The color the clouds are drawn in; they may be darker than the sky.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_alpha",      QRE_G_FLOAT, 0, 1,
	  "Opacity the clouds are composited over the sky with; 0 takes them out.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_coverage",   QRE_G_FLOAT, 0, 1,
	  "How much of the sky the clouds cover.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_density",    QRE_G_FLOAT, 0, 10,
	  "Optical density of the volumetric cloud layer at every quality level.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_speed",      QRE_G_FLOAT, 0, 4,
	  "How fast the cloud layer drifts.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_quality",    QRE_G_INT, 0, QR_SKY_CLOUDS_MAX_QUALITY,
	  "0 low, 1 medium, 2 high, 3 ultra; all levels use volumetric clouds.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_height",     QRE_G_FLOAT, 1, 300000,
	  "Height of the cloud layer over the camera, in world units.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_clouds_thickness",  QRE_G_FLOAT, 1, 300000,
	  "Depth of the cloud layer, in world units.", NULL, NULL, QRE_COND_PHYSICAL_SKY },

	{ "Cirrus", "rt_sky_cirrus",         QRE_G_BOOL,  0, 0,
	  "Enable high-altitude ice-crystal cirrus wisps above cumulus clouds.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cirrus_coverage",   QRE_G_FLOAT, 0, 1,
	  "Sky coverage fraction of the high-altitude cirrus layer.", NULL, "rt_sky_cirrus", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cirrus_density",    QRE_G_FLOAT, 0, 2,
	  "Optical thickness of the cirrus filaments.", NULL, "rt_sky_cirrus", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cirrus_height",     QRE_G_FLOAT, 1000, 600000,
	  "Altitude of the cirrus sheet in world units.", NULL, "rt_sky_cirrus", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cirrus_speed",      QRE_G_FLOAT, 0, 4,
	  "Drift speed multiplier for cirrus wisps.", NULL, "rt_sky_cirrus", QRE_COND_PHYSICAL_SKY },

	{ "Cosmic & Planets", "rt_sky_cosmic_preset", QRE_G_INT, 0, 5,
	  "Showcase presets: 0 manual, 1 Milky Way, 2 Twin-Planet Nebula, 3 Ringed Gas Giant, 4 Alien Void + Volcanic World, 5 Deep Galaxies.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cosmic_style",      QRE_G_INT,   0, 4,
	  "Manual cosmic backdrop style (0 off, 1 Milky Way, 2 Nebula Rift, 3 Alien Void, 4 Deep Galaxies).", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cosmic_intensity",  QRE_G_FLOAT, 0, 4,
	  "Brightness multiplier for the one-shot baked cosmic backdrop.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cosmic_seed",       QRE_G_FLOAT, 0, 1000,
	  "Random seed offset for cosmic backdrop patterns.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cosmic_scale",      QRE_G_FLOAT, 0.2, 4,
	  "Frequency scale for cosmic clouds and galaxies.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cosmic_color1",     QRE_G_COLOR, 0, 0,
	  "Primary cosmic tint color.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_cosmic_color2",     QRE_G_COLOR, 0, 0,
	  "Secondary cosmic tint color.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_space_factor",      QRE_G_FLOAT, 0, 1,
	  "Blend from Earth atmosphere (0) to airless deep space (1).", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_planet",            QRE_G_BOOL,  0, 0,
	  "Enable an analytic 4K hero planet in manual cosmic mode.", NULL, NULL, QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_planet_type",       QRE_G_INT,   0, 2,
	  "Planet surface style: 0 rocky/cratered, 1 banded gas giant, 2 volcanic night-glow.", NULL, "rt_sky_planet", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_planet_size",       QRE_G_FLOAT, 0.2, 3,
	  "Angular size multiplier for the hero planet.", NULL, "rt_sky_planet", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_planet_pitch",      QRE_G_FLOAT, -89, 89,
	  "Sky pitch of the hero planet (negative aims above horizon).", NULL, "rt_sky_planet", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_planet_yaw",        QRE_G_FLOAT, -180, 180,
	  "Compass yaw of the hero planet in degrees.", NULL, "rt_sky_planet", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_planet_rings",      QRE_G_BOOL,  0, 0,
	  "Draw tilted planetary rings with Cassini division and shadow casting.", NULL, "rt_sky_planet", QRE_COND_PHYSICAL_SKY },
	{ NULL,  "rt_sky_planet_ring_tilt",  QRE_G_FLOAT, 0, 85,
	  "Tilt angle of the planetary ring plane in degrees.", NULL, "rt_sky_planet", QRE_COND_PHYSICAL_SKY },

	{ "", "rt_physical_sun",        QRE_G_BOOL,  0, 0,
	  "1 enables sunlight and makes the sun the source of the god rays, following rt_sky_sun_pitch and rt_sky_sun_yaw; 0 disables sunlight and uses the bright areas of the classic sky texture for the god rays instead." },
	{ "Sun", "rt_sky_sun",              QRE_G_FLOAT, 0, 10,
	  "Strength of the sun: 1 is a usable daylight, 0 turns it off.", NULL, "rt_physical_sun" },
	{ NULL,  "rt_sky_sun_disc",         QRE_G_FLOAT, 0, 20,
	  "Brightness multiplier of the sun disc in the procedural sky; the sunlight itself is rt_sky_sun." },
	{ NULL,  "rt_sky_sun_color",        QRE_G_COLOR, 0, 0,
	  "The color of the sun: its light, the disc in the procedural sky and everything that reads it (the indirect sun, the god rays, the fog's shafts).",
	  NULL },
	{ NULL,  "rt_sky_sun_size",         QRE_G_FLOAT, 0, 10,
	  "Sun disc size multiplier: 1 keeps the original size, 0 hides the disc without disabling sunlight." },
	{ NULL,  "rt_sky_sun_pitch",        QRE_G_FLOAT, -180, 180,
	  "The pitch the sun stands at." },
	{ NULL,  "rt_sky_sun_yaw",          QRE_G_FLOAT, -180, 180,
	  "The yaw the sun stands at." },
	{ NULL,  "Set sun position",    QRE_G_BUTTON, 0, 0,
	  "Place the sun by aiming: it follows the crosshair, and the fire button leaves it where it points (that press is swallowed).",
	  "rt_sky_sun_edit" },

	{ "", "rt_sky_godrays",                QRE_G_BOOL,  0, 0,
	  "Draw the sun shafts." },
	{ "God rays", "rt_sky_godrays_intensity", QRE_G_FLOAT, 0, 4,
	  "Strength of the sun shafts.", NULL, "rt_sky_godrays" },
	{ NULL,  "rt_sky_godrays_sky_threshold", QRE_G_FLOAT, 0, 1,
	  "How bright a sky area must be to pull the god rays to itself; the rays come from the centre of everything above it, and from the brightest point when nothing is (0 leaves the brightest point alone)." },
	{ NULL,  "rt_sky_godrays_quality", QRE_G_INT, 0, 4,
	  "Sun-shaft resolution and cost: low, medium, high, ultra or extreme." },
	{ NULL,  "rt_light_shafts", QRE_G_BOOL, 0, 0,
	  "Draw the light shafts of projectors and custom spot lights that enable them." },
	{ NULL,  "rt_light_shafts_resolution", QRE_G_INT, 0, 2,
	  "Light-shaft quality: low, medium or high. Higher settings trace more of each emitter's area, for softer and steadier shafts, and cost more.", NULL, "rt_light_shafts" },

	{ "Volumetric fog", "rt_volume_type",    QRE_G_INT,   0, 2,
	  "0 off, 1 a simple depth-based fog (the density and the color below), 2 the volumetric pass the sky light feeds." },
	{ NULL,  "rt_volume_scatter",            QRE_G_FLOAT, 0, 1,
	  "Density of the simple depth-based fog (mode 1)." },
	{ NULL,  "rt_volume_ambient",            QRE_G_FLOAT, 0, 8,
	  "Brightness of the simple fog's color, which is the sky's flat color (mode 1)." },
	{ NULL,  "rt_volume_far",                QRE_G_FLOAT, 0, 4000,
	  "How far from the camera the volumetric volume reaches (mode 2)." },

	{ "Tonemap", "rt_tonemap_white",         QRE_G_FLOAT, 1, 40,
	  "HDR white point: lower values make highlights (the sun, bright lights) brighter and clip them sooner; higher values preserve more cloud and highlight detail." },
	{ NULL,      "rt_tonemap_chroma",        QRE_G_FLOAT, 0, 1,
	  "Color preservation after the tone operator: 0 keeps the operator's own color response, 1 restores the input hue and saturation at the mapped brightness." },
	{ NULL,      "rt_tonemap_desat",         QRE_G_FLOAT, 0, 1,
	  "Optional highlight desaturation after color preservation: 0 keeps the mapped color, 1 bleeds overexposed highlights to white." },
	{ NULL,      "rt_tonemap_max_log",       QRE_G_FLOAT, -4, 4,
	  "Top of the HDR luminance range the tone curve covers: higher keeps more highlight detail before the shoulder." },
	{ NULL,      "rt_tonemap_min_log",       QRE_G_FLOAT, -12, 0,
	  "Bottom of the HDR luminance range the tone curve covers: lower keeps more shadow detail." },
};

static char     qre_globals_snapshot[countof (qre_globals)][QRE_SNAPSHOT_MAX];
static qboolean qre_globals_snapshot_set[countof (qre_globals)];
static char     qre_globals_disk_snapshot[countof (qre_globals)][QRE_SNAPSHOT_MAX];
static qboolean qre_globals_disk_snapshot_set[countof (qre_globals)];

static const char *QRE_GlobalCvarName (const qre_global_t *g)
{
	return (g->type == QRE_G_BUTTON) ? g->action : g->name;
}

static qboolean QRE_GlobalCondMet (int cond)
{
	switch (cond)
	{
	case QRE_COND_PHYSICAL_SKY:
	{
		cvar_t *var = Cvar_FindVar ("rt_physical_sky");

		return (var && CVAR_TO_BOOL (*var)) ? true : false;
	}
	default:
		return true;
	}
}

static void QRE_TakeGlobalsSnapshot (qboolean take_disk)
{
	int i;

	for (i = 0; i < (int)countof (qre_globals); i++)
	{
		const char *name = QRE_GlobalCvarName (&qre_globals[i]);
		cvar_t     *var = name ? Cvar_FindVar (name) : NULL;

		if (!var)
		{
			qre_globals_snapshot_set[i] = false;
			qre_globals_snapshot[i][0] = '\0';
		}
		else
		{
			qre_globals_snapshot_set[i] = true;
			q_strlcpy (qre_globals_snapshot[i], var->string ? var->string : "", sizeof (qre_globals_snapshot[i]));
		}

		if (take_disk)
		{
			qre_globals_disk_snapshot_set[i] = qre_globals_snapshot_set[i];
			q_strlcpy (qre_globals_disk_snapshot[i], qre_globals_snapshot[i], sizeof (qre_globals_disk_snapshot[i]));
		}
	}
}

static qboolean QRE_GlobalsTouched (void)
{
	int i;

	for (i = 0; i < (int)countof (qre_globals); i++)
	{
		cvar_t *var;

		if (!qre_globals_snapshot_set[i])
			continue;

		// the sky settings of a level are the module's: it keeps their global
		// values in the config (see rt_lights.c), whatever the tab's scope
		if (RT_SkySettings_IsManaged (QRE_GlobalCvarName (&qre_globals[i])))
			continue;

		var = Cvar_FindVar (QRE_GlobalCvarName (&qre_globals[i]));
		if (var && strcmp (var->string ? var->string : "", qre_globals_snapshot[i]))
			return true;
	}

	return false;
}

// Whether the global sky settings changed in this session (writes config.cfg
// without forcing a level section in qray.lights.yaml).
static qboolean QRE_SkyGlobalTouched (void)
{
	if (qre.mode != QRE_MODE_LIGHT)
		return false;

	return RT_SkySettings_GlobalDirty ();
}

static void QRE_GlobalsRestore (qboolean to_disk)
{
	const qboolean *set = to_disk ? qre_globals_disk_snapshot_set : qre_globals_snapshot_set;
	const char (*snap)[QRE_SNAPSHOT_MAX] = to_disk ? qre_globals_disk_snapshot : qre_globals_snapshot;
	int i;

	for (i = 0; i < (int)countof (qre_globals); i++)
	{
		const char *name = QRE_GlobalCvarName (&qre_globals[i]);

		if (!set[i])
			continue;
		// Sky-managed cvars are restored by RT_SkySettings_RestoreCheckpoint /
		// RT_SkySettings_EndSession; restoring them here clobbers the active scope.
		if (RT_SkySettings_IsManaged (name))
			continue;
		QR_Editor_HostCvarSet (name, snap[i]);
	}
}

static void QRE_GlobalColorGet (const char *name, float rgb[3])
{
	if (!strcmp (name, "rt_sky_color"))
		RT_GetSkyColor (rgb);
	else if (!strcmp (name, "rt_sky_sun_color"))
		RT_GetSunColor (rgb);
	else if (!strcmp (name, "rt_sky_moon_color"))
		RT_GetMoonColor (rgb);
	else if (!strcmp (name, "rt_sky_cosmic_color1"))
		RT_GetCosmicPrimaryColor (rgb);
	else if (!strcmp (name, "rt_sky_cosmic_color2"))
		RT_GetCosmicSecondaryColor (rgb);
	else if (!strcmp (name, "rt_globallight"))
		RT_GetGlobalLightColor (rgb);
	else
		RT_GetSkyCloudsColor (rgb);
}

static void QRE_GlobalColorSet (const char *name, const float rgb[3])
{
	QR_Editor_HostCvarSet (name, va ("%d %d %d",
	                    (int)(CLAMP (0.0f, rgb[0], 1.0f) * 255.0f + 0.5f),
	                    (int)(CLAMP (0.0f, rgb[1], 1.0f) * 255.0f + 0.5f),
	                    (int)(CLAMP (0.0f, rgb[2], 1.0f) * 255.0f + 0.5f)));
}

static qboolean QRE_GlobalSectionVisible (const char *condition)
{
	if (!condition)
		return true;

	const char *p = condition;

	while (*p)
	{
		char name[64];
		int  n = 0;

		while (*p && *p != '|' && n < (int)sizeof (name) - 1)
			name[n++] = *p++;
		name[n] = '\0';

		if (*p == '|')
			p++;

		cvar_t *var = Cvar_FindVar (name);

		if (var && CVAR_TO_BOOL (*var))
			return true;
	}

	return false;
}

// The Global tab's scope switch: on, the sky, sun and cloud settings belong to
// the config and every level shares them; off, they are saved in the current
// level's own section and win over the config there.
static void QRE_SkyScopeCheckbox (void)
{
	int value = qre.sky_global ? 1 : 0;

	if (QR_GUI_Checkbox ("Global settings", &value,
	                     "On: the sky, sun and cloud settings below are global -- the config carries them and every level shares them. "
	                     "Off: they are saved for this level only, and a level's own settings win over the global ones. "
	                     "Switching the box puts the values of the chosen scope on screen."))
	{
		qre.sky_global = value ? true : false;
		if (Tasks_IsWorker ())
			qre_actions.sky_scope = qre.sky_global ? 0 : 1;
		else
			RT_SkySettings_SetScope (!qre.sky_global);
	}
}

static void QRE_DrawGlobalIntControl (const qre_global_t *g, int value)
{
	if (!strcmp (g->name, "rt_light_shafts_resolution"))
	{
		static const char *const resolutions[] = { "low", "medium", "high" };

		value = CLAMP (0, value, 2);
		if (QR_GUI_Combo ("light_shafts_resolution", &value, resolutions,
		                  (int)countof (resolutions), g->tip))
			QR_Editor_HostCvarSet (g->name, va ("%d", value));
	}
	else if (!strcmp (g->name, "rt_sky_godrays_quality"))
	{
		static const char *const resolutions[] = {
			"low", "medium", "high", "ultra", "extreme"
		};

		value = CLAMP (0, value, 4);
		if (QR_GUI_Combo ("sunshafts_resolution", &value, resolutions,
		                  (int)countof (resolutions), g->tip))
			QR_Editor_HostCvarSet (g->name, va ("%d", value));
	}
	else if (QR_GUI_SliderInt (g->name, &value, (int)g->min, (int)g->max, g->tip))
		QR_Editor_HostCvarSet (g->name, va ("%d", value));
}

static void QRE_DrawTimeOfDayPresets (const char *cvar_name)
{
	static const struct { const char *label; const char *hour; } presets[] = {
		{ "Dawn", "6.15" }, { "Noon", "12" }, { "Sunset", "17.85" }, { "Twilight", "18.25" }, { "Night", "0" },
	};

	if (strcmp (cvar_name, "rt_sky_time") != 0)
		return;

	for (int p = 0; p < (int)countof (presets); p++)
	{
		if (p > 0)
			QR_GUI_SameLine ();
		if (QR_GUI_Button (presets[p].label))
		{
			QR_Editor_HostCvarSet ("rt_sky_time_enable", "1");
			QR_Editor_HostCvarSet ("rt_sky_time", presets[p].hour);
		}
	}
}

static void QRE_LightGlobalTab (void)
{
	const char *section = NULL;
	qboolean    section_hidden = false;
	int         i;

	QR_GUI_LabelDim ("the light system itself: the sky, its clouds and the sun");
	QR_GUI_Spacing ();

	{
		int pause = qre.pause_world ? 1 : 0;

		if (QR_GUI_Checkbox ("Pause world", &pause,
		                     "Hold the server and the client clock while the editor runs, so every animation stands still (on by default). Off, the world keeps running around the editor camera."))
			QRE_SetWorldPaused (pause != 0);

		QR_GUI_Separator ();
	}

	for (i = 0; i < (int)countof (qre_globals); i++)
	{
		const qre_global_t *g = &qre_globals[i];
		cvar_t             *var;

		if (!QRE_GlobalCondMet (g->cond))
			continue;

		if (g->section && (!section || strcmp (section, g->section)))
		{
			section = g->section;
			section_hidden = !QRE_GlobalSectionVisible (g->show_when);

			if (!section_hidden)
			{
				if (!g->show_when && g->cond == QRE_COND_NONE)
					QR_GUI_Separator ();
				if (!strcmp (g->section, "Sky"))
					QRE_SkyScopeCheckbox ();
				if (section[0])
					QR_GUI_Label (section);
			}
		}

		if (section_hidden)
			continue;

		if (g->type == QRE_G_BUTTON)
		{
			// a mode rather than a value: the press turns the aiming on and the
			// fire button ends it, so the caption says when it is running
			cvar_t *mode = Cvar_FindVar (g->action);
			char    caption[128];

			if (mode && CVAR_TO_BOOL (*mode))
				q_snprintf (caption, sizeof (caption), "%s (aiming: fire places it)", g->name);
			else
				q_snprintf (caption, sizeof (caption), "%s", g->name);
			if (QR_GUI_Button (caption))
				QR_Editor_HostCvarSet (g->action, "1");
			QR_GUI_Tooltip (g->tip);
			continue;
		}

		var = Cvar_FindVar (g->name);

		if (!var)
		{
			QR_GUI_LabelDim (va ("%s: no such cvar", g->name));
			continue;
		}

		switch (g->type)
		{
		case QRE_G_BOOL:
		{
			int value = CVAR_TO_BOOL (*var) ? 1 : 0;

			if (QR_GUI_Checkbox (g->label ? g->label : g->name, &value, g->tip))
				QR_Editor_HostCvarSet (g->name, value ? "1" : "0");
			break;
		}
		case QRE_G_FLOAT:
		{
			float value = var->value;

			if (!strcmp (g->name, "rt_sky_sun_yaw") && (value < -180.0f || value > 180.0f))
			{
				value = anglemod (value);
				if (value > 180.0f)
					value -= 360.0f;
			}
			if (QR_GUI_SliderFloat (g->name, &value, g->min, g->max, g->tip))
				QR_Editor_HostCvarSet (g->name, va ("%.4g", value));
			QRE_DrawTimeOfDayPresets (g->name);
			break;
		}
		case QRE_G_INT:
			QRE_DrawGlobalIntControl (g, (int)(var->value + 0.5f));
			break;
		case QRE_G_COLOR:
		{
			float rgb[3];

			QRE_GlobalColorGet (g->name, rgb);
			if (QR_GUI_ColorHex (g->name, rgb, NULL, g->tip))
				QRE_GlobalColorSet (g->name, rgb);
			break;
		}
		default:
			break;
		}

		{
			const char *baseline = RT_SkySettings_IsManaged (g->name)
			                       ? RT_SkySettings_ActiveBaseline (g->name)
			                       : NULL;
			qboolean    changed;

			if (!baseline && qre_globals_snapshot_set[i])
				baseline = qre_globals_snapshot[i];
			changed = (baseline != NULL) &&
			          strcmp (var->string ? var->string : "", baseline) != 0;

			if (QR_GUI_ResetButton (g->name, changed) && baseline)
				QR_Editor_HostCvarSet (g->name, baseline);
		}
	}

	// The level's fog itself: the color and the density are map data, not cvars,
	// so edits apply directly via Fog_Update on the main thread while the getters
	// keep the widgets in step with the map.
	QR_GUI_Label ("Fog");

	{
		int fog_en = Fog_Enabled () ? 1 : 0;

		if (QR_GUI_Checkbox ("fog_enabled", &fog_en, "Whether the level's fog is drawn at all."))
			QRE_HostSetFogEnabled (fog_en ? true : false);
		if (QR_GUI_ResetButton ("fog_enabled", Fog_Enabled () != qre.snap_fog_enabled))
			QRE_HostSetFogEnabled (qre.snap_fog_enabled);
	}

	float    color[4];
	float    density = Fog_GetDensity ();
	qboolean changed = false;

	Fog_GetColor (color);
	color[3] = 1.0f;

	if (QR_GUI_ColorHex ("fog_color", color, NULL, "The color of the level's fog."))
		changed = true;
	if (QR_GUI_ResetButton ("fog_color", QRE_FogFloatDiffers (color[0], qre.snap_fog_color[0]) ||
	                                        QRE_FogFloatDiffers (color[1], qre.snap_fog_color[1]) ||
	                                        QRE_FogFloatDiffers (color[2], qre.snap_fog_color[2])))
	{
		VectorCopy (qre.snap_fog_color, color);
		changed = true;
	}
	if (QR_GUI_SliderFloat ("fog_density", &density, 0.0f, 4.0f, "How thick the level's fog is; 0 turns it off."))
		changed = true;
	if (QR_GUI_ResetButton ("fog_density", QRE_FogFloatDiffers (density, qre.snap_fog_density)))
	{
		density = qre.snap_fog_density;
		changed = true;
	}

	if (changed)
		QRE_HostSetFog (density, color[0], color[1], color[2]);

	QR_GUI_Spacing ();
	QR_GUI_LabelDim ("the values above are saved to the config by Save; Cancel puts them back");
	QR_GUI_LabelDim ("the fog is part of the level's session: it goes to qray.lights.yaml");

	QR_GUI_Separator ();
	if (QR_GUI_Button ("Regenerate from map"))
		qre.regen_prompt = true;
	QR_GUI_Tooltip ("Mark the level's light models (rt_level_light_models) as light materials and write their entries to qray.materials.yaml (created if missing).");
}

// ---------------------------------------------------------------------------
// The Custom tab: the lights this level does not have, authored here and stored
// in <gamedir>/qray/lights.yaml (one section per level).
// ---------------------------------------------------------------------------
static void QRE_SelectCustomLight (int index)
{
	int                count = 0;
	rt_custom_light_t *lights = RT_CustomLights (&count);

	if (index < 0 || index >= count)
	{
		qre.sel_light_valid = false;
		memset (&qre.sel_light, 0, sizeof (qre.sel_light));
		qre.pick_name[0] = '\0';
		return;
	}

	memset (&qre.sel_light, 0, sizeof (qre.sel_light));
	qre.pick_name[0] = '\0';
	qre.sel_light_valid = true;
	qre.sel_light.ready = true;
	qre.sel_light.kind = RT_LIGHT_KIND_CUSTOM;
	qre.sel_light.uniqueID = (uint64_t)UINT32_MAX + 1 + (uint64_t)index;
	VectorCopy (lights[index].origin, qre.sel_light.position);
	if (lights[index].has_offset)
		VectorAdd (qre.sel_light.position, lights[index].offset, qre.sel_light.position);
	qre.sel_light.radius = METRIC_TO_QUAKEUNIT (lights[index].radius);
	VectorCopy (lights[index].color, qre.sel_light.color);

	{
		vec3_t dir, angles;

		VectorSubtract (qre.sel_light.position, qre.cam_origin, dir);
		if (VectorLength (dir) < 1.0f)
			return;

		VectorAngles (dir, NULL, angles);
		cl.viewangles[YAW] = angles[YAW];
		cl.viewangles[PITCH] = angles[PITCH];
	}
}

enum
{
	QRE_CUSTOM_F_RADIUS = 0,
	QRE_CUSTOM_F_INTENSITY,
	QRE_CUSTOM_F_ORIGIN,
	QRE_CUSTOM_F_OFFSET,
	QRE_CUSTOM_F_COLOR,
	QRE_CUSTOM_F_STYLE,
	QRE_CUSTOM_F_SPOT,
	QRE_CUSTOM_F_DIR,
	QRE_CUSTOM_F_ANGLE_INNER,
	QRE_CUSTOM_F_ANGLE_OUTER,
	QRE_CUSTOM_F_SHAFTS,
	QRE_CUSTOM_F_SHAFTS_POWER,
	QRE_CUSTOM_F_SHAFTS_DIST,
	QRE_CUSTOM_F_SHAFTS_FALLOFF,
};

static qboolean QRE_CustomOriginal (int index, rt_custom_light_t *out)
{
	// the snapshot slot the live light came from: a removal shifts the live
	// list, so the index alone no longer identifies the original entry
	const int snap = (index >= 0 && index < RT_CUSTOM_LIGHTS_MAX) ? qre.snap_custom_map[index] : -1;

	if (snap >= 0 && snap < qre.snap_custom_count)
	{
		*out = qre.snap_custom[snap];
		return true;
	}

	memset (out, 0, sizeof (*out));
	out->radius = RT_CUSTOM_RADIUS_DEFAULT;
	out->intensity = RT_CUSTOM_INTENSITY_DEFAULT;
	out->color[0] = out->color[1] = out->color[2] = 1.0f;
	out->dir[0] = 1.0f;
	out->angle_outer = 30.0f;
	out->light_shafts_power = 1.0f;
	out->light_shafts_distance = 0.0f;
	out->light_shafts_falloff = 1.0f;
	return false;
}

static qboolean QRE_CustomShaftFieldChanged (const rt_custom_light_t *l, const rt_custom_light_t *orig, int field)
{
	switch (field)
	{
	case QRE_CUSTOM_F_SHAFTS:         return l->light_shafts != orig->light_shafts;
	case QRE_CUSTOM_F_SHAFTS_POWER:   return l->light_shafts_power != orig->light_shafts_power;
	case QRE_CUSTOM_F_SHAFTS_DIST:    return l->light_shafts_distance != orig->light_shafts_distance;
	case QRE_CUSTOM_F_SHAFTS_FALLOFF: return l->light_shafts_falloff != orig->light_shafts_falloff;
	default:                          return false;
	}
}

static qboolean QRE_CustomFieldChanged (const rt_custom_light_t *l, const rt_custom_light_t *orig, int field)
{
	switch (field)
	{
	case QRE_CUSTOM_F_RADIUS:    return l->radius != orig->radius;
	case QRE_CUSTOM_F_INTENSITY: return l->intensity != orig->intensity;
	case QRE_CUSTOM_F_ORIGIN:    return memcmp (l->origin, orig->origin, sizeof (l->origin)) != 0;
	case QRE_CUSTOM_F_OFFSET:    return l->has_offset != orig->has_offset ||
		                                (l->has_offset && memcmp (l->offset, orig->offset, sizeof (l->offset)) != 0);
	case QRE_CUSTOM_F_COLOR:     return memcmp (l->color, orig->color, sizeof (l->color)) != 0;
	case QRE_CUSTOM_F_STYLE:     return l->style != orig->style;
	case QRE_CUSTOM_F_SPOT:      return l->spot != orig->spot;
	case QRE_CUSTOM_F_DIR:       return memcmp (l->dir, orig->dir, sizeof (l->dir)) != 0;
	case QRE_CUSTOM_F_ANGLE_INNER: return l->angle_inner != orig->angle_inner;
	case QRE_CUSTOM_F_ANGLE_OUTER: return l->angle_outer != orig->angle_outer;
	default: return QRE_CustomShaftFieldChanged (l, orig, field);
	}
}

static void QRE_CustomResetField (rt_custom_light_t *l, const rt_custom_light_t *orig, int field)
{
	switch (field)
	{
	case QRE_CUSTOM_F_RADIUS:    l->radius = orig->radius; break;
	case QRE_CUSTOM_F_INTENSITY: l->intensity = orig->intensity; break;
	case QRE_CUSTOM_F_ORIGIN:    VectorCopy (orig->origin, l->origin); break;
	case QRE_CUSTOM_F_OFFSET:
		l->has_offset = orig->has_offset;
		VectorCopy (orig->offset, l->offset);
		break;
	case QRE_CUSTOM_F_COLOR:     VectorCopy (orig->color, l->color); break;
	case QRE_CUSTOM_F_STYLE:     l->style = orig->style; break;
	case QRE_CUSTOM_F_SPOT:      l->spot = orig->spot; break;
	case QRE_CUSTOM_F_DIR:       VectorCopy (orig->dir, l->dir); break;
	case QRE_CUSTOM_F_ANGLE_INNER: l->angle_inner = orig->angle_inner; break;
	case QRE_CUSTOM_F_ANGLE_OUTER: l->angle_outer = orig->angle_outer; break;
	case QRE_CUSTOM_F_SHAFTS:    l->light_shafts = orig->light_shafts; break;
	case QRE_CUSTOM_F_SHAFTS_POWER: l->light_shafts_power = orig->light_shafts_power; break;
	case QRE_CUSTOM_F_SHAFTS_DIST:  l->light_shafts_distance = orig->light_shafts_distance; break;
	case QRE_CUSTOM_F_SHAFTS_FALLOFF: l->light_shafts_falloff = orig->light_shafts_falloff; break;
	default: break;
	}
	RT_CustomLightValidate (l);
}

static void QRE_DrawCustomLightShaftControls (rt_custom_light_t *l, const rt_custom_light_t *orig)
{
	int shafts = l->light_shafts ? 1 : 0;

	if (QR_GUI_Checkbox ("light_shafts", &shafts,
	                     "Draw the spot's cone as volumetric shafts in the air; the direction, cone and colour are the light's own."))
		l->light_shafts = shafts ? true : false;
	if (QR_GUI_ResetButton ("light_shafts", QRE_CustomFieldChanged (l, orig, QRE_CUSTOM_F_SHAFTS)))
		QRE_CustomResetField (l, orig, QRE_CUSTOM_F_SHAFTS);

	if (QR_GUI_SliderFloat ("light_shafts_power", &l->light_shafts_power, 0.0f, 16.0f,
	                        "Opacity and brightness of this custom light's volumetric shafts without shrinking their distance (0 turns them off)."))
	{
	}
	if (QR_GUI_ResetButton ("light_shafts_power",
	                        QRE_CustomFieldChanged (l, orig, QRE_CUSTOM_F_SHAFTS_POWER)))
		QRE_CustomResetField (l, orig, QRE_CUSTOM_F_SHAFTS_POWER);

	if (QR_GUI_SliderFloat ("light_shafts_distance", &l->light_shafts_distance, 0.0f, 25.0f,
	                        "How far the volumetric shafts reach in meters (0.5..25). Set 0 for automatic distance."))
	{
	}
	if (QR_GUI_ResetButton ("light_shafts_distance",
	                        QRE_CustomFieldChanged (l, orig, QRE_CUSTOM_F_SHAFTS_DIST)))
		QRE_CustomResetField (l, orig, QRE_CUSTOM_F_SHAFTS_DIST);

	if (QR_GUI_SliderFloat ("light_shafts_falloff", &l->light_shafts_falloff, 0.0f, 4.0f,
	                        "How quickly the shafts fade with distance (0 = nearly steady until the end fade, 1 = smooth default fade, higher = steeper near-lamp decay)."))
	{
	}
	if (QR_GUI_ResetButton ("light_shafts_falloff",
	                        QRE_CustomFieldChanged (l, orig, QRE_CUSTOM_F_SHAFTS_FALLOFF)))
		QRE_CustomResetField (l, orig, QRE_CUSTOM_F_SHAFTS_FALLOFF);

	QR_GUI_Separator ();
	QR_GUI_SectionHeader ("Light shafts (global)");
	QRE_LightShaftGlobalControls (false);
}

static void QRE_CustomLightsTab (void)
{
	int                count = 0;
	rt_custom_light_t *lights = RT_CustomLights (&count);
	char               labels[RT_CUSTOM_LIGHTS_MAX][32];
	const char        *items[RT_CUSTOM_LIGHTS_MAX];
	char               buf[96];
	int                selected = -1;
	int                choice = -1;
	int                i;

	QR_GUI_LabelDim ("lights the level does not have, kept in qray.lights.yaml");

	q_snprintf (buf, sizeof (buf), "%d of %d on this level", count, RT_CUSTOM_LIGHTS_MAX);
	QR_GUI_LabelDim (buf);
	QR_GUI_Spacing ();

	if (QR_GUI_Button ("Add light"))
	{
		// the light is created where the crosshair points: the cursor mode goes
		// off so the camera aims, and the fire button drops it (in_sdl.c)
		qre.custom_cloning = false;
		qre.custom_placing = true;
		QRE_CursorMode (false);
	}

	QR_GUI_Spacing ();

	for (i = 0; i < count; i++)
	{
		q_snprintf (labels[i], sizeof (labels[i]), "Light %d", i + 1);
		items[i] = labels[i];

		if (qre.sel_light_valid && qre.sel_light.kind == RT_LIGHT_KIND_CUSTOM &&
		    qre.sel_light.uniqueID == (uint64_t)UINT32_MAX + 1 + (uint64_t)i)
			selected = i;
	}

	if (selected >= 0)
		choice = selected;

	if (count > 0)
	{
		if (QR_GUI_ComboFiltered ("light", &choice, items, count,
		                          "The lights this level carries; pick one and the form below edits it."))
		{
			QRE_SelectCustomLight (choice);
			selected = choice;
		}

		QR_GUI_Spacing ();
	}

	if (selected >= 0 && selected < count)
	{
		rt_custom_light_t *l = &lights[selected];
		rt_custom_light_t  orig;
		qboolean           has_orig;
		char               label[48];
		int                style = CLAMP (0, l->style, RT_CUSTOM_STYLE_COUNT - 1);
		float              rgb[3];

		has_orig = QRE_CustomOriginal (selected, &orig);

		q_snprintf (label, sizeof (label), "Light %d", selected + 1);
		QR_GUI_PushID (label);

		{
			const char *tip = "A light the editor authored: uploaded like a dlight, with a style of its own.";
			float       offs[3];

			if (QR_GUI_SliderFloat ("light_radius", &l->radius, 0.0f, 10.0f,
			                        "The size of the light, in rt_dlight_radius units."))
			{
			}
			if (QR_GUI_ResetButton ("light_radius", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_RADIUS)))
				QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_RADIUS);

			if (QR_GUI_SliderFloat ("light_intensity", &l->intensity, 0.0f, 100.0f, tip))
			{
			}
			if (QR_GUI_ResetButton ("light_intensity", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_INTENSITY)))
				QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_INTENSITY);

			if (QR_GUI_Vec3Input ("origin", l->origin, -32768.0f, 32768.0f, "Where the light is, in Quake units."))
			{
			}
			if (QR_GUI_ResetButton ("origin", has_orig && QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_ORIGIN)))
				QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_ORIGIN);

			offs[0] = l->offset[0];
			offs[1] = l->offset[1];
			offs[2] = l->offset[2];
			{
				const int changed = QR_GUI_Vec3Input ("light_offset", offs, -128.0f, 128.0f, "A shift from the origin, X Y Z.");

				if (changed)
				{
					l->has_offset = true;
					if (changed & 1)
						l->offset[0] = offs[0];
					if (changed & 2)
						l->offset[1] = offs[1];
					if (changed & 4)
						l->offset[2] = offs[2];
				}
			}
			if (QR_GUI_ResetButton ("light_offset", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_OFFSET)))
				QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_OFFSET);

			rgb[0] = l->color[0];
			rgb[1] = l->color[1];
			rgb[2] = l->color[2];
			if (QR_GUI_ColorHex ("light_color", rgb, NULL, "The color of the light."))
			{
				l->color[0] = rgb[0];
				l->color[1] = rgb[1];
				l->color[2] = rgb[2];
			}
			if (QR_GUI_ResetButton ("light_color", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_COLOR)))
				QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_COLOR);

			if (QR_GUI_Combo ("light_style", &style, rt_custom_style_names, RT_CUSTOM_STYLE_COUNT,
			                  "The light style the light flickers with, like the map's own lights (steady, candle, ...)."))
			{
				l->style = style;
			}
			if (QR_GUI_ResetButton ("light_style", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_STYLE)))
				QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_STYLE);

			{
				int spot = l->spot ? 1 : 0;

				if (QR_GUI_Checkbox ("light_spot", &spot,
				                     "Make the light a cone (a spotlight) instead of a sphere, aimed by its direction."))
				{
					l->spot = spot ? true : false;
					RT_CustomLightValidate (l);
				}
			}
			if (QR_GUI_ResetButton ("light_spot", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_SPOT)))
				QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_SPOT);

			if (l->spot)
			{
				if (QR_GUI_Vec3Input ("light_dir", l->dir, -1.0f, 1.0f,
				                      "The axis of the cone, X Y Z (normalized when uploaded)."))
				{
					RT_CustomLightValidate (l);
				}
				if (QR_GUI_ResetButton ("light_dir", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_DIR)))
					QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_DIR);

				if (QR_GUI_SliderFloat ("light_angle_inner", &l->angle_inner, 0.0f, l->angle_outer,
				                        "The cone's full-intensity core, in degrees."))
				{
					RT_CustomLightValidate (l);
				}
				if (QR_GUI_ResetButton ("light_angle_inner", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_ANGLE_INNER)))
					QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_ANGLE_INNER);

				if (QR_GUI_SliderFloat ("light_angle_outer", &l->angle_outer, l->angle_inner, 90.0f,
				                        "Where the cone falls to nothing, in degrees."))
				{
					RT_CustomLightValidate (l);
				}
				if (QR_GUI_ResetButton ("light_angle_outer", QRE_CustomFieldChanged (l, &orig, QRE_CUSTOM_F_ANGLE_OUTER)))
					QRE_CustomResetField (l, &orig, QRE_CUSTOM_F_ANGLE_OUTER);

				QRE_DrawCustomLightShaftControls (l, &orig);
			}

			if (QR_GUI_Button ("Duplicate"))
			{
				rt_custom_light_t *copy = RT_CustomLights_Ensure ();

				if (copy)
				{
					int new_count = 0;

					// every property, and a small step up so the copy is visible
					// next to the original straight away
					*copy = *l;
					copy->origin[2] += 32.0f;

					(void)RT_CustomLights (&new_count);
					if (new_count > 0)
						qre.snap_custom_map[new_count - 1] = -1; // the copy has no original
					QRE_SelectCustomLight (new_count - 1);
				}
				else
				{
					QRE_Notify ("no room for another custom light");
				}
			}
			QR_GUI_SameLine ();
			if (QR_GUI_Button ("Clone"))
			{
				qre.clone_source = *l;
				qre.custom_cloning = true;
				qre.custom_placing = false;
				QRE_CursorMode (false);
			}
			QR_GUI_SameLine ();
			if (QR_GUI_Button ("Remove"))
			{
				// the live list shifts below: a drag or a gizmo that targets a
				// light by index must not outlive the removal, and the snapshot
				// mapping follows the shift
				QRE_CancelLightDrag ();
				QRE_CustomGizmoCancel ();

				if (selected >= 0 && selected < RT_CUSTOM_LIGHTS_MAX - 1)
					memmove (qre.snap_custom_map + selected, qre.snap_custom_map + selected + 1,
					         (size_t)(RT_CUSTOM_LIGHTS_MAX - 1 - selected) * sizeof (qre.snap_custom_map[0]));
				qre.snap_custom_map[RT_CUSTOM_LIGHTS_MAX - 1] = -1;

				RT_CustomLights_Remove (selected);
				qre.sel_light_valid = false;
				QR_GUI_PopID ();
				return;
			}
		}

		QR_GUI_PopID ();
	}
}

// The Entity tab: every generated light of the frame -- a material light, a
// legacy dlight, a light entity of the map -- the way the Custom tab lists its
// own lights. The list is the frame's, so it follows what is drawn.
static const char *QRE_LightKindName (int kind)
{
	switch (kind)
	{
	case RT_LIGHT_KIND_MATERIAL: return "material";
	case RT_LIGHT_KIND_DLIGHT:   return "dlight";
	case RT_LIGHT_KIND_MAP:      return "map";
	default:                     return "custom";
	}
}

static void QRE_SelectEntityLight (const rt_tracked_light_t *l)
{
	vec3_t dir, angles;

	qre.sel_light = *l;
	qre.sel_light_valid = true;

	VectorSubtract (qre.sel_light.position, qre.cam_origin, dir);
	if (VectorLength (dir) < 1.0f)
		return;

	VectorAngles (dir, NULL, angles);
	cl.viewangles[YAW] = angles[YAW];
	cl.viewangles[PITCH] = angles[PITCH];
}

static void QRE_LightEntityFields (void)
{
	char        ikey[RT_LIGHT_NAME_MAX];
	rt_light_t *inst = NULL;
	rt_light_t *shared = NULL;
	rt_light_t *light = NULL;

	if (qre.sel_light_valid && qre.sel_light.kind != RT_LIGHT_KIND_CUSTOM && qre.sel_light.name[0])
	{
		RT_LIGHT_MakeKey (qre.sel_light.name, qre.sel_light.uniqueID, ikey, sizeof (ikey));
		inst = RT_LIGHT_Find (ikey);
		shared = RT_LIGHT_Ensure (qre.sel_light.name);
		light = inst ? inst : shared;
	}

	if (light)
	{
		const rt_light_t *orig_inst = QRE_LightOriginal (ikey);
		const rt_light_t *orig_shared = QRE_LightOriginal (qre.sel_light.name);
		const rt_light_t *orig;
		qboolean          group = false;
		qboolean          ge_changed;
		float             value;
		int               radius_mixed;

		// group_edit at the very top: whether an edit touches the whole group
		{
			int ge = inst ? 0 : 1;

			if (QR_GUI_Checkbox ("group_edit", &ge,
			                     "Edit every light of this group (the emitter's model) at once. Off gives this light an entry of its own; on drops it and takes the group's values back."))
			{
				if (ge)
				{
					// back into the group: the instance entry goes and the
					// group's values apply again; touch ikey so the writer
					// drops any persisted #uniqueID block from qray.lights.yaml
					RT_LIGHT_Remove (ikey);
					QRE_TouchLight (ikey);
					Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
					inst = NULL;
					light = RT_LIGHT_Ensure (qre.sel_light.name);
					if (light)
					{
						light->group_edit = true;
						if (!RT_LIGHT_HasFields (light))
							QRE_LightJoinGroup (light);
						else
							QRE_TouchLight (light->name);
					}
				}
				else
				{
					// its own entry: the values in effect move into it and the
					// group stops touching this light
					rt_light_t *own = RT_LIGHT_Ensure (ikey);

					if (own)
					{
						if (light)
							QRE_LightCopyFields (own, light);
						own->group_edit = false;
						QRE_TouchLight (own->name);
						inst = own;
						light = own;
					}
				}
			}
		}

		ge_changed = orig_inst
		             ? (inst == NULL || inst->group_edit != orig_inst->group_edit)
		             : (inst != NULL || (light && light->group_edit != (orig_shared ? orig_shared->group_edit : true)));

		if (QR_GUI_ResetButton ("group_edit", ge_changed))
		{
			if (orig_inst)
			{
				// Restore the baseline instance override instead of deleting it.
				rt_light_t *own = RT_LIGHT_Ensure (ikey);

				if (own)
				{
					*own = *orig_inst;
					QRE_TouchLight (ikey);
					Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
					inst = own;
					light = own;
				}
			}
			else
			{
				// Baseline had no instance override: drop ikey and restore shared group_edit.
				if (inst)
				{
					RT_LIGHT_Remove (ikey);
					QRE_TouchLight (ikey);
					Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
					inst = NULL;
					light = RT_LIGHT_Ensure (qre.sel_light.name);
				}
				if (light)
				{
					light->group_edit = orig_shared ? orig_shared->group_edit : true;
					if (!RT_LIGHT_HasFields (light))
						QRE_LightJoinGroup (light);
					else
						QRE_TouchLight (light->name);
				}
			}
		}

		if (!light)
			return;

		orig = QRE_LightOriginal (light->name);
		group = (inst == NULL && light->group_edit) ? true : false;

		radius_mixed = group ? QRE_LightGroupMixedMask (light, QRE_LIGHT_F_RADIUS) : 0;
		value = light->has_radius ? light->radius : QRE_LightDefaultRadius (qre.sel_light.kind);
		if (QR_GUI_SliderFloatMixed ("light_radius", &value, 0.0f, 10.0f, radius_mixed,
		                             "The light's size: a light a model casts takes this fraction of the model's own size (rt_dlight_radius is the default fraction), a map light takes it as its size in rt_dlight_radius units."))
			QRE_LightWrite (light, QRE_LIGHT_F_RADIUS, value, 0, 0, false);
		if (QR_GUI_ResetButton ("light_radius", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_RADIUS)))
			QRE_LightResetField (light, QRE_LIGHT_F_RADIUS);
		if (!radius_mixed)
		{
			char buf[96];

			/* a model's light is as big as the model: the slider is the fraction
			   of that, everything else is an absolute size */
			if (qre.sel_light.kind == RT_LIGHT_KIND_MATERIAL)
				q_snprintf (buf, sizeof (buf), "%.2f x the model's own size", value);
			else
				q_snprintf (buf, sizeof (buf), "radius %.1f game units", METRIC_TO_QUAKEUNIT (value));

			QR_GUI_LabelDim (buf);
		}

		value = light->has_intensity ? light->intensity : QRE_LightDefaultIntensity (qre.sel_light.kind);
		if (QR_GUI_SliderFloatMixed ("light_intensity", &value, 0.0f, 100.0f,
		                             (group && QRE_LightGroupMixedMask (light, QRE_LIGHT_F_INTENSITY)) ? 1 : 0,
		                             "The brightness of the light: a multiplier of its color."))
			QRE_LightWrite (light, QRE_LIGHT_F_INTENSITY, value, 0, 0, false);
		if (QR_GUI_ResetButton ("light_intensity", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_INTENSITY)))
			QRE_LightResetField (light, QRE_LIGHT_F_INTENSITY);

		{
			float         offs[3];
			unsigned char mixed[3];
			int           mask;

			offs[0] = light->has_offset ? light->offset[0] : 0.0f;
			offs[1] = light->has_offset ? light->offset[1] : 0.0f;
			offs[2] = light->has_offset ? light->offset[2] : 0.0f;

			mask = group ? QRE_LightGroupMixedMask (light, QRE_LIGHT_F_OFFSET) : 0;
			mixed[0] = (mask & 1) ? 1 : 0;
			mixed[1] = (mask & 2) ? 1 : 0;
			mixed[2] = (mask & 4) ? 1 : 0;

			int           changed;

			changed = QR_GUI_Vec3InputMixed ("light_offset", offs, -128.0f, 128.0f, mixed,
			                                 "The offset of the light from the emitter's pivot point (its origin), X Y Z.");
			if (changed & 1)
				QRE_LightWrite (light, QRE_LIGHT_F_OFFSET_X, offs[0], 0, 0, false);
			if (changed & 2)
				QRE_LightWrite (light, QRE_LIGHT_F_OFFSET_Y, offs[1], 0, 0, false);
			if (changed & 4)
				QRE_LightWrite (light, QRE_LIGHT_F_OFFSET_Z, offs[2], 0, 0, false);
			if (QR_GUI_ResetButton ("light_offset", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_OFFSET)))
				QRE_LightResetField (light, QRE_LIGHT_F_OFFSET);
		}

		{
			int   en = light->has_color ? 1 : 0;
			float rgb[3];

			VectorCopy (light->has_color ? light->color : vec3_origin, rgb);
			if (QR_GUI_ColorHexMixed ("light_color", rgb, &en,
			                          (group && QRE_LightGroupMixedMask (light, QRE_LIGHT_F_COLOR)) ? 1 : 0,
			                          "An explicit color of the light, replacing the emitter's own."))
			{
				if (!en)
					QRE_LightWrite (light, QRE_LIGHT_F_COLOR, -1.0f, 0, 0, false);
				else
					QRE_LightWrite (light, QRE_LIGHT_F_COLOR, rgb[0], rgb[1], rgb[2], false);
			}
			if (QR_GUI_ResetButton ("light_color", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_COLOR)))
				QRE_LightResetField (light, QRE_LIGHT_F_COLOR);
		}

		{
			const char *items[RT_CUSTOM_STYLE_COUNT + 1];
			int         style = light->has_style ? light->style + 1 : 0;
			int         i;

			items[0] = "NONE";
			for (i = 0; i < RT_CUSTOM_STYLE_COUNT; i++)
				items[i + 1] = rt_custom_style_names[i];

			if (group && QRE_LightGroupMixedMask (light, QRE_LIGHT_F_STYLE))
				style = -1;

			if (QR_GUI_Combo ("light_style", &style, (const char *const *)items, RT_CUSTOM_STYLE_COUNT + 1,
			                  "Force a light style on this emitter, overriding its own: the light follows that style's animation. NONE keeps the emitter's own."))
				QRE_LightWrite (light, QRE_LIGHT_F_STYLE, (float)(style - 1), 0, 0, false);
			if (QR_GUI_ResetButton ("light_style", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_STYLE)))
				QRE_LightResetField (light, QRE_LIGHT_F_STYLE);
		}

		{
			int spot = light->spot ? 1 : 0;

			if (QR_GUI_CheckboxMixed ("light_spot", &spot,
			                          (group && QRE_LightGroupMixedMask (light, QRE_LIGHT_F_SPOT)) ? 1 : 0,
			                          "Make the light a cone (a spotlight) instead of a sphere: this light's own entry aims it and sets the angles, a group entry sets the angles alone."))
				QRE_LightWrite (light, QRE_LIGHT_F_SPOT, 0, 0, 0, spot != 0);
			if (QR_GUI_ResetButton ("light_spot", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_SPOT)))
				QRE_LightResetField (light, QRE_LIGHT_F_SPOT);
		}

		if (!group)
		{
			float dir[3] = { light->dir[0], light->dir[1], light->dir[2] };

			if (QR_GUI_Vec3Input ("light_dir", dir, -1.0f, 1.0f, "The axis the cone looks along, X Y Z."))
				QRE_LightWrite (light, QRE_LIGHT_F_DIR, dir[0], dir[1], dir[2], 0);
			if (QR_GUI_ResetButton ("light_dir", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_DIR)))
				QRE_LightResetField (light, QRE_LIGHT_F_DIR);
		}
		else
		{
			QR_GUI_LabelDim ("direction: the light's own geometry faces it; a group entry sets the angles alone");
		}

		{
			float inner = light->angle_inner;
			float outer = light->angle_outer;

			if (QR_GUI_SliderFloat ("angle_inner", &inner, 0.0f, 90.0f,
			                        "The cone's full-intensity core, in degrees."))
				QRE_LightWrite (light, QRE_LIGHT_F_ANGLE, inner, outer, 0, 0);
			if (QR_GUI_ResetButton ("angle_inner", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_ANGLE)))
				QRE_LightResetField (light, QRE_LIGHT_F_ANGLE);

			if (QR_GUI_SliderFloat ("angle_outer", &outer, 0.0f, 90.0f,
			                        "The cone's edge, in degrees."))
				QRE_LightWrite (light, QRE_LIGHT_F_ANGLE, inner, outer, 0, 0);
			if (QR_GUI_ResetButton ("angle_outer", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_ANGLE)))
				QRE_LightResetField (light, QRE_LIGHT_F_ANGLE);
		}

		if (qre.sel_light.kind == RT_LIGHT_KIND_MATERIAL || qre.sel_light.kind == RT_LIGHT_KIND_DLIGHT)
		{
			int fr = light->force_rasterize ? 1 : 0;
			if (QR_GUI_CheckboxMixed ("force_rasterize", &fr,
			                          (group && QRE_LightGroupMixedMask (light, QRE_LIGHT_F_FRAST)) ? 1 : 0,
			                          "Draw the emitter in the rasterized path."))
				QRE_LightWrite (light, QRE_LIGHT_F_FRAST, 0, 0, 0, fr != 0);
			if (QR_GUI_ResetButton ("force_rasterize", QRE_LightFieldChanged (light, orig, QRE_LIGHT_F_FRAST)))
				QRE_LightResetField (light, QRE_LIGHT_F_FRAST);
		}
	}
	else if (qre.sel_light_valid && qre.sel_light.kind == RT_LIGHT_KIND_CUSTOM)
	{
		QR_GUI_LabelDim ("a custom light is selected (edit it in the Custom tab)");
	}
	else if (qre.sel_light_valid)
	{
		QR_GUI_LabelDim ("this light has no emitter name: there is nothing to save its fields to");
	}
	else
	{
		QR_GUI_Label ("nothing selected");
	}
}

static void QRE_LightEntityList (void)
{
	const rt_tracked_light_t *lights;
	int                       order[RT_TRACKED_LIGHTS_MAX];
	int                       count = 0, live = 0, i, j;
	char                      buf[96];

	lights = RT_TRACK_Lights (&count);

	for (i = 0; i < count; i++)
	{
		const rt_tracked_light_t *l = &lights[i];

		if (l->kind == RT_LIGHT_KIND_CUSTOM)
			continue;

		for (j = 0; j < live; j++)
		{
			const rt_tracked_light_t *o = &lights[order[j]];

			if (o->kind == l->kind && o->uniqueID == l->uniqueID && !strcmp (o->name, l->name))
				break;
		}
		if (j < live)
			continue;

		for (j = live; j > 0; j--)
		{
			const rt_tracked_light_t *o = &lights[order[j - 1]];
			const int                 cmp = strcmp (o->name, l->name);

			if (cmp < 0 || (cmp == 0 && (o->kind < l->kind ||
			                             (o->kind == l->kind && o->uniqueID <= l->uniqueID))))
				break;

			order[j] = order[j - 1];
		}

		order[j] = i;
		live++;
	}

	q_snprintf (buf, sizeof (buf), "%d generated light%s in the frame", live, live == 1 ? "" : "s");
	QR_GUI_LabelDim (buf);
	QR_GUI_Spacing ();

	if (live > 0)
	{
		char        labels[RT_TRACKED_LIGHTS_MAX][MAX_QPATH + 32];
		const char *items[RT_TRACKED_LIGHTS_MAX];
		int         selected = -1;
		int         choice = -1;

		for (j = 0; j < live; j++)
		{
			const rt_tracked_light_t *l = &lights[order[j]];

			if (l->name[0])
				q_snprintf (labels[j], sizeof (labels[j]), "%s  [%s]", l->name, QRE_LightKindName (l->kind));
			else
				q_snprintf (labels[j], sizeof (labels[j]), "(no emitter)  [%s]", QRE_LightKindName (l->kind));

			items[j] = labels[j];

			if (qre.sel_light_valid && qre.sel_light.kind == l->kind &&
			    qre.sel_light.uniqueID == l->uniqueID && !strcmp (qre.sel_light.name, l->name))
				selected = j;
		}

		if (selected >= 0)
			choice = selected;

		if (QR_GUI_ComboFiltered ("light", &choice, items, live,
		                          "The lights this frame generated; pick one and the form below edits it."))
			QRE_SelectEntityLight (&lights[order[choice]]);

		QR_GUI_Spacing ();
	}

	QRE_LightEntityFields ();
}

static void QRE_BuildLightPanelGUI (void)
{
	int         panel_w = glwidth / 4;
	rt_light_t *inst = NULL;
	char        ikey[RT_LIGHT_NAME_MAX];

	if (panel_w < 352)
		panel_w = 352;

	QR_GUI_BeginPanel ("qr_light_editor", glwidth - panel_w, 0, panel_w, glheight);

	QR_GUI_Label ("LIGHT EDITOR");
	QRE_RefreshSelectedLight ();
	if (qre.sel_light_valid && qre.sel_light.kind != RT_LIGHT_KIND_CUSTOM && qre.sel_light.name[0])
	{
		// "(own)" marks a light that left its group and has an entry of its
		// own, keyed by the emitter and the instance id (the fields below use
		// the same key).
		RT_LIGHT_MakeKey (qre.sel_light.name, qre.sel_light.uniqueID, ikey, sizeof (ikey));
		inst = RT_LIGHT_Find (ikey);
	}
	QR_GUI_Spacing ();

	{
		static const char *const tabs[] = { "Entity", "Custom", "Global" };
		int reset = 0;

		QR_GUI_Tabs ("light_tabs", tabs, (int)countof (tabs), &qre.light_tab, &reset);
		if (reset)
			qre.reset_prompt = true;
		QR_GUI_Spacing ();
	}

	QRE_PanelActionRow (QRE_RequestExit);

	if (qre.light_tab == 2)
	{
		// the global tab: the sky, its clouds, the sun and the fog
		QRE_LightGlobalTab ();
		QR_GUI_EndScroll ();
		QR_GUI_EndPanel ();
		return;
	}

	if (qre.light_tab == 1)
	{
		// the custom tab: the lights this level does not have
		QRE_CustomLightsTab ();
		QR_GUI_EndScroll ();
		QR_GUI_EndPanel ();
		return;
	}

	if (qre.sel_light_valid && qre.sel_light.kind != RT_LIGHT_KIND_CUSTOM)
	{
		char buf[RT_LIGHT_NAME_MAX + 64];

		q_snprintf (buf, sizeof (buf), "light: %s%s", qre.sel_light.name[0] ? qre.sel_light.name : "(no emitter name)",
		            inst ? "  (own)" : "");
		QR_GUI_LabelDim (buf);
		q_snprintf (buf, sizeof (buf), "at %.0f %.0f %.0f   radius %.1f",
		            qre.sel_light.position[0], qre.sel_light.position[1], qre.sel_light.position[2],
		            qre.sel_light.radius);
		QR_GUI_LabelDim (buf);

		if (qre.sel_light.kind == RT_LIGHT_KIND_MATERIAL)
		{
			rt_material_t *m = qre.sel_light.name[0] ? RT_MAT_Find (qre.sel_light.name) : NULL;

			if (m && m->has_light_color)
				QR_GUI_LabelDim ("casts a dlight (light_color)");
			else
				QR_GUI_LabelDim ("no dlight: the material has no light_color");
		}
		else
		{
			QR_GUI_LabelDim (qre.sel_light.kind == RT_LIGHT_KIND_DLIGHT ? "a legacy dlight" : "a map light entity");
		}
	}
	else
	{
		QR_GUI_LabelDim ("aim at a light wireframe and press the fire button");
	}
	QR_GUI_Spacing ();

	QRE_LightEntityList ();

	QR_GUI_EndScroll ();
	QR_GUI_EndPanel ();
}

static void QRE_DrawHints (void)
{
	static const char *const lines[] = {
		"QR MATERIAL EDITOR",
		"LMB - select the face under the crosshair",
		"WASD + mouse - fly    Shift - faster    jump/movedown - up/down",
		"Tab - the cursor mode (the panel) / fly again",
		"Esc - editor menu    ~ - console",
	};
	static const char *const light_lines[] = {
		"QR LIGHT EDITOR",
		"LMB - pick a light in the list (Entity tab) or under the crosshair",
		"WASD + mouse - fly    Shift - faster    jump/movedown - up/down",
		"Tab - the cursor mode (the panel) / fly again",
		"Esc - editor menu    ~ - console",
	};
	const char *const *shown = (qre.mode == QRE_MODE_LIGHT) ? light_lines : lines;

	if (qre.choosing)
		return;

	QR_GUI_DrawHint (shown, (int)countof (light_lines));
}

static void QRE_BuildFlyingOverlay (void)
{
	QR_GUI_DrawCrosshair ();

	if (qre.light_dragging)
		QR_GUI_LabelBottomRight ("Press LMB to drop the light, Esc to return it");
	else if (qre.custom_cloning)
		QR_GUI_LabelBottomRight ("Press LMB to paste the cloned light source to crosshair");
	else if (qre.custom_placing)
		QR_GUI_LabelBottomRight ("Press LMB to add new light at crosshair position");
}

// ---------------------------------------------------------------------------
// Panel: per-frame bookkeeping
// ---------------------------------------------------------------------------

static void QRE_Frame (void)
{
	static keydest_t prev_key_dest = key_game;

	if (qre.stop_pending)
	{
		qre.stop_pending = false;
		QRE_StopEditor (qre.stop_pending_restore);
		return;
	}

	// the level went away or entered intermission / incomplete signon under the
	// editor: drop it cleanly (nothing is restored onto the new map)
	if (cls.state != ca_connected || !cl.worldmodel || cls.signon != SIGNONS || cl.intermission)
	{
		QRE_StopEditor (false);
		return;
	}

	// While the console is up it owns the input; coming back, the panel needs
	// its free cursor again (the console re-activated the relative mouse mode).
	// The grab is host state: the drain (QR_Editor_DrainActions) applies it.
	if (qre.panel_open && prev_key_dest != key_game && key_dest == key_game)
		qre_actions.cursor_reclaim = true;
	prev_key_dest = key_dest;

	if (QR_Editor_Flying ())
		QRE_DoPick (false);

	if (qre.light_dragging)
		QRE_UpdateLightDrag ();

	// the dirty materials are flushed on the host path (QR_Editor_FlushDirty
	// from SCR_UpdateScreen) before the frame's marking reads the flag
}

// The dirty materials of the editor, flushed where the frame can still take
// them into account: SCR_UpdateScreen calls this on the main thread before
// V_RenderView, whose R_MarkSurfaces reads rt_require_static_submit
// synchronously. Flushing later (from the setup or GUI task) leaves the first
// frame after an edit with stale static geometry and defers the re-submit.
void QR_Editor_FlushDirty (void)
{
	// what the tasks recorded reaches the host state first (cvars, commands,
	// the cursor, a queued stop and a queued reset), then the materials are
	// re-synthesized and the world's static re-submit is requested
	QRE_DrainActions ();

	if (!qre.active)
		return;

	QRE_FlushDirty ();
}

// Applies what the editor recorded from a task on the host thread: the panel
// runs in SCR_DrawGUI while the cvars, the command buffer, the cursor and the
// file dialog belong to the host, and the render tasks read cvars. The frame's
// SCR_UpdateScreen calls this before V_RenderView.
void QR_Editor_DrainActions (void)
{
	QRE_DrainActions ();
}

static void QRE_TextureBrowserGUI (void)
{
	char chosen[MAX_QPATH];
	int  action;
	int  count;

	if (!qre.texture_browser_open)
		return;

	count = qre_textbrowser_loading ? 0 : qre_textbrowser_count;
	action = QR_GUI_TextureBrowser (qre_textbrowser_items, qre_textbrowser_item_sources,
	                                qre_textbrowser_item_trees, count,
	                                qre_textbrowser_revision, QRE_ActiveGameName (),
	                                qre_textbrowser_loading ? 1 : 0,
	                                QRE_TexturePreviewFor, (void *)1, chosen, sizeof (chosen));

	if (action == 1)
	{
		const int g = qre.texture_browser_group;
		const int p = qre.texture_browser_param;

		qre.texture_browser_open = false;
		QRE_SetText (g, p, chosen);
	}
	else if (action == 2)
	{
		qre.texture_browser_open = false;
	}
}

static void QRE_DrawChooser (void)
{
	int answer = QR_GUI_DialogVertical ("QuakeRay v." ENGINE_VER_STRING,
	                            "Choose the editor to run on this level (Esc closes).",
	                            "Material Editor", "Light Editor", "Exit");

	if (answer == 1)
		QRE_StartMode (QRE_MODE_MATERIAL);
	else if (answer == 2)
		QRE_StartMode (QRE_MODE_LIGHT);
	else if (answer == 3)
		QRE_RequestExit ();
}

void QR_Editor_DrawPanel (cb_context_t *cbx)
{
	(void)cbx;

	if (!qre.active)
		return;

	QRE_Frame ();
	if (!qre.active || qre_actions.stop)
		return;

	// while the console is up it owns the screen; the editor state is kept
	if (key_dest != key_game)
		return;

	// The whole editor interface is ImGui: the panel, the crosshair and the
	// hints. SCR_UpdateScreen can run more than once per host frame.
	if (!QR_GUI_BeginFrame ((unsigned int)host_framecount, (float)host_frametime, glx, gly, glwidth, glheight, vid.height))
		return;

	qre.panel_drawing = true;

	if (qre.choosing)
	{
		QRE_DrawChooser ();
	}
	else if (qre.reset_prompt)
	{
		int answer = QR_GUI_DialogCentered ("QuakeRay v." ENGINE_VER_STRING,
		    "This will remove all your saved work and all materials/light and everything will be set to default. Are you REALLY SURE?",
		    "Yes", "No");

		if (answer != 0)
		{
			qre.reset_prompt = false;
			qre.reset_pending = (answer == 1);
		}
	}
	else if (qre.regen_prompt)
	{
		int answer = QR_GUI_DialogCentered ("QuakeRay v." ENGINE_VER_STRING,
		    "This will mark the level's light models as lights\nand write them to qray.materials.yaml\n(created if missing). Continue?",
		    "Yes", "No");

		if (answer != 0)
		{
			qre.regen_prompt = false;
			qre.regen_pending = (answer == 1);
		}
	}
	else if (qre.exit_prompt)
	{
		int answer = QR_GUI_DialogCentered ("QuakeRay v." ENGINE_VER_STRING,
		                                    "Save your changes?", "Yes", "No");

		if (answer == 1)
		{
			qre.exit_prompt = false;
			qre.prompt_from_flying = false;
			QRE_SessionSave ();
		}
		else if (answer == 2)
		{
			qre.exit_prompt = false;
			qre.prompt_from_flying = false;
			QRE_SessionDiscard ();
		}
	}
	else if (qre.panel_open)
	{
		if (qre.mode == QRE_MODE_LIGHT)
			QRE_BuildLightPanelGUI ();
		else
			QRE_BuildPanelGUI ();
	}
	else
		QRE_BuildFlyingOverlay ();

	if (qre.texture_browser_open)
	{
		QRE_TextureBrowserGUI ();
	}
	else
	{
		QRE_DrawHints ();
		QRE_DrawOverlay ();
		RT_DtalDebugDrawGui (CVAR_TO_INT32 (rt_dtal_debug), (unsigned int)host_framecount, (float)host_frametime,
		                     glx, gly, glwidth, glheight, vid.height);
	}

	qre.panel_drawing = false;

	QR_GUI_EndFrame ();
}

// ---------------------------------------------------------------------------
// Input hooks
// ---------------------------------------------------------------------------

qboolean QR_Editor_KeyEvent (int key, qboolean down)
{
	if (!qre.active || key_dest != key_game)
		return false;

	// while the panel is open its events are consumed at the SDL level
	// (QR_Editor_GuiProcessEvent); only the flying mode is left here
	if (qre.panel_open)
		return false;

	if (key == K_TAB && down)
	{
		// the other half of the Tab toggle: the panel takes the cursor
		qre.custom_placing = false;
		qre.custom_cloning = false;
		QRE_CursorMode (true);
		return true;
	}

	if (key == K_ESCAPE && down)
	{
		if (qre.custom_dragging)
		{
			QRE_CustomGizmoCancel ();
			return true;
		}
		if (qre.light_dragging)
		{
			QRE_CancelLightDrag ();
			return true;
		}
		if (qre.custom_placing || qre.custom_cloning)
		{
			qre.custom_placing = false;
			qre.custom_cloning = false;
			QRE_CursorMode (true);
			return true;
		}
		QRE_RequestExit ();
		return true;
	}

	return false;
}

// ---------------------------------------------------------------------------
// The axis gizmo: the world-axis arrows of the selected custom light are the
// drag handles (they are drawn in QRE_DrawLightWireframes). A press near one of
// them in screen space starts a drag along that axis, the motion moves the light
// and the release ends it.
// ---------------------------------------------------------------------------

#define QRE_GIZMO_LEN 12.0f // the drawn length of an axis arrow, world units

static int QRE_CustomSelectedIndex (void)
{
	int count = 0;
	int index;

	if (!qre.sel_light_valid || qre.sel_light.kind != RT_LIGHT_KIND_CUSTOM ||
	    qre.sel_light.uniqueID <= (uint64_t)UINT32_MAX)
		return -1;

	(void)RT_CustomLights (&count);
	index = (int)(qre.sel_light.uniqueID - ((uint64_t)UINT32_MAX + 1));
	return (index >= 0 && index < count) ? index : -1;
}

static void QRE_GizmoOrigin (const rt_custom_light_t *l, vec3_t out)
{
	VectorCopy (l->origin, out);
	if (l->has_offset)
		VectorAdd (out, l->offset, out);
}

static void QRE_GizmoAxis (const rt_custom_light_t *l, int axis, vec3_t out)
{
	out[0] = out[1] = out[2] = 0.0f;
	out[axis] = 1.0f;
	if (l->spot && axis < 2)
	{
		const float length = sqrtf (l->dir[0] * l->dir[0] + l->dir[1] * l->dir[1]);

		if (length > 1e-6f)
		{
			out[0] = (axis == 0 ? l->dir[0] : -l->dir[1]) / length;
			out[1] = (axis == 0 ? l->dir[1] : l->dir[0]) / length;
		}
	}
}

#define QRE_SPOT_ARC_RADIUS (QRE_GIZMO_LEN * 1.2f)
#define QRE_SPOT_ARC_SEGS 24
#define QRE_SPOT_ARC_SWEEP 300.0f

static void QRE_SpotArcBasis (const rt_custom_light_t *light, int axis, vec3_t u, vec3_t v)
{
	QRE_GizmoAxis (light, (axis + 1) % 3, u);
	QRE_GizmoAxis (light, (axis + 2) % 3, v);
}

static qboolean QRE_SpotArcProject (const rt_custom_light_t *light, const vec3_t center, int axis, float *xy)
{
	const float deg2rad = 3.14159265f / 180.0f;
	vec3_t      u, v;
	int         i;

	QRE_SpotArcBasis (light, axis, u, v);

	for (i = 0; i <= QRE_SPOT_ARC_SEGS; i++)
	{
		const float a = QRE_SPOT_ARC_SWEEP * (float)i / (float)QRE_SPOT_ARC_SEGS * deg2rad;
		const float cs = cosf (a), sn = sinf (a);
		vec3_t      p;
		int         k;

		for (k = 0; k < 3; k++)
			p[k] = center[k] + QRE_SPOT_ARC_RADIUS * (cs * u[k] + sn * v[k]);

		if (!QRE_WorldToScreen (p, &xy[i * 2], &xy[i * 2 + 1]))
			return false;
	}

	return true;
}

static void QRE_DrawSpotDirArcs (const rt_custom_light_t *light, const vec3_t center, const uint32_t axis_color[3])
{
	const float deg2rad = 3.14159265f / 180.0f;
	const float head_angle = 28.0f * deg2rad;
	const float head_len = QRE_SPOT_ARC_RADIUS * 0.22f;
	const float end_angle = QRE_SPOT_ARC_SWEEP * deg2rad;
	float       xy[(QRE_SPOT_ARC_SEGS + 1) * 2];
	int         a;

	for (a = 1; a < 3; a++)
	{
		vec3_t u, v, end, radial, tangent;
		float  ex, ey, ec, es;
		int    i, k;

		if (!QRE_SpotArcProject (light, center, a, xy))
			continue;

		QR_GUI_DrawPolyline (xy, QRE_SPOT_ARC_SEGS + 1, axis_color[a], 8.0f);

		QRE_SpotArcBasis (light, a, u, v);
		ec = cosf (end_angle);
		es = sinf (end_angle);

		for (k = 0; k < 3; k++)
		{
			radial[k] = ec * u[k] + es * v[k];
			tangent[k] = -es * u[k] + ec * v[k];
			end[k] = center[k] + QRE_SPOT_ARC_RADIUS * radial[k];
		}

		if (!QRE_WorldToScreen (end, &ex, &ey))
			continue;

		for (i = 0; i < 2; i++)
		{
			const float side = (i == 0) ? 1.0f : -1.0f;
			const float ch = cosf (head_angle), sh = sinf (head_angle);
			vec3_t      wing;
			float       wx, wy;

			for (k = 0; k < 3; k++)
				wing[k] = end[k] + head_len * (-ch * tangent[k] + side * sh * radial[k]);

			if (!QRE_WorldToScreen (wing, &wx, &wy))
				continue;

			xy[0] = ex;
			xy[1] = ey;
			xy[2] = wx;
			xy[3] = wy;
			QR_GUI_DrawPolyline (xy, 2, axis_color[a], 8.0f);
		}
	}
}

static void QRE_DrawGizmoAxisArrows (const rt_custom_light_t *light, const vec3_t pos, const uint32_t axis_color[3])
{
	vec3_t adir, tup, tip, head;
	float  ox, oy;
	int    a, h;

	if (!QRE_WorldToScreen (pos, &ox, &oy))
		return;

	for (a = 0; a < 3; a++)
	{
		float tx, ty, hx, hy, w;
		float xy[4];

		QRE_GizmoAxis (light, a, adir);
		for (int k = 0; k < 3; k++)
			tip[k] = pos[k] + QRE_GIZMO_LEN * adir[k];
		if (!QRE_WorldToScreen (tip, &tx, &ty))
			continue;

		xy[0] = ox;
		xy[1] = oy;
		xy[2] = tx;
		xy[3] = ty;
		QR_GUI_DrawPolyline (xy, 2, axis_color[a], 8.0f);

		QRE_GizmoAxis (light, (a + 1) % 3, tup);

		w = CLAMP (0.4f, QRE_DepthToCamera (pos) * 0.003f, 8.0f);

		for (h = 0; h < 2; h++)
		{
			VectorCopy (tip, head);
			VectorMA (head, -QRE_GIZMO_LEN * 0.28f, adir, head);
			VectorMA (head, (h == 0 ? 1.0f : -1.0f) * w * 6.0f, tup, head);

			if (!QRE_WorldToScreen (head, &hx, &hy))
				continue;

			xy[0] = tx;
			xy[1] = ty;
			xy[2] = hx;
			xy[3] = hy;
			QR_GUI_DrawPolyline (xy, 2, axis_color[a], 8.0f);
		}
	}
}

static void QRE_DrawGizmoArrows (void)
{
	int                index = QRE_CustomSelectedIndex ();
	int                count = 0;
	rt_custom_light_t *custom;
	uint32_t           axis_color[3];
	vec3_t             pos;

	if (index < 0)
		return;

	custom = RT_CustomLights (&count);
	if (index >= count)
		return;

	axis_color[0] = RT_PackColorToUint32 (255, 64, 64, 255);
	axis_color[1] = RT_PackColorToUint32 (64, 255, 64, 255);
	axis_color[2] = RT_PackColorToUint32 (64, 128, 255, 255);

	QRE_GizmoOrigin (&custom[index], pos);
	QRE_DrawGizmoAxisArrows (&custom[index], pos, axis_color);

	if (custom[index].spot)
		QRE_DrawSpotDirArcs (&custom[index], pos, axis_color);
}

// World space to screen pixels, with the view the editor camera uses.
static qboolean QRE_WorldToScreen (const vec3_t p, float *out_x, float *out_y)
{
	const float deg2rad = 3.14159265f / 180.0f;
	vec3_t      forward, right, up, d;
	float       depth, tan_x, tan_y;

	if (glwidth <= 0 || glheight <= 0)
		return false;

	AngleVectors (r_refdef.viewangles, forward, right, up);
	VectorSubtract (p, r_refdef.vieworg, d);

	depth = DotProduct (d, forward);
	if (depth <= QRE_NEAR_CLIP)
		return false;

	tan_y = tanf (r_fovy * deg2rad * 0.5f);
	tan_x = tan_y * ((float)glwidth / (float)glheight);
	if (tan_x <= 0.0f || tan_y <= 0.0f)
		return false;

	*out_x = (0.5f + 0.5f * (DotProduct (d, right) / depth) / tan_x) * (float)glwidth;
	*out_y = (0.5f - 0.5f * (DotProduct (d, up) / depth) / tan_y) * (float)glheight;
	return true;
}

static float QRE_DistToSegment (float px, float py, float x0, float y0, float x1, float y1)
{
	const float dx = x1 - x0, dy = y1 - y0;
	const float len2 = dx * dx + dy * dy;
	float       t = 0.0f, qx, qy;

	if (len2 > 0.0f)
		t = CLAMP (0.0f, ((px - x0) * dx + (py - y0) * dy) / len2, 1.0f);

	qx = x0 + dx * t;
	qy = y0 + dy * t;
	return sqrtf ((px - qx) * (px - qx) + (py - qy) * (py - qy));
}

static qboolean QRE_CustomGizmoBegin (float mx, float my)
{
	int                index = QRE_CustomSelectedIndex ();
	int                count = 0;
	rt_custom_light_t *lights;
	rt_custom_light_t *l;
	vec3_t             origin, tip;
	float              ox, oy;
	int                a, axis = -1;

	if (index < 0)
		return false;

	lights = RT_CustomLights (&count);
	l = &lights[index];
	QRE_GizmoOrigin (l, origin);

	if (!QRE_WorldToScreen (origin, &ox, &oy))
		return false;

	if (mx < 0.0f)
		return false;

	if (l->spot)
	{
		float best = 10.0f;
		float xy[(QRE_SPOT_ARC_SEGS + 1) * 2];

		for (a = 1; a < 3; a++)
		{
			float d = 1e30f;
			int   i;

			if (!QRE_SpotArcProject (l, origin, a, xy))
				continue;

			for (i = 0; i < QRE_SPOT_ARC_SEGS; i++)
			{
				const float seg = QRE_DistToSegment (mx, my, xy[i * 2], xy[i * 2 + 1],
				                                     xy[(i + 1) * 2], xy[(i + 1) * 2 + 1]);

				if (seg < d)
					d = seg;
			}

			if (d < best)
			{
				best = d;
				axis = a;
			}
		}
	}

	if (axis >= 0)
	{
		qre.custom_dragging = true;
		qre.custom_drag_dir = true;
		qre.custom_drag_axis = axis;
		qre.custom_drag_index = index;
		QRE_GizmoAxis (l, axis, qre.custom_drag_vector);
		VectorCopy (l->origin, qre.custom_drag_origin);
		VectorCopy (l->dir, qre.custom_drag_dir_start);

		if (qre.custom_drag_dir_start[0] == 0.0f && qre.custom_drag_dir_start[1] == 0.0f &&
		    qre.custom_drag_dir_start[2] == 0.0f)
		{
			qre.custom_drag_dir_start[0] = 1.0f;
			VectorCopy (qre.custom_drag_dir_start, l->dir);
		}

		qre.custom_drag_mouse[0] = mx;
		qre.custom_drag_mouse[1] = my;
		return true;
	}

	{
		float best = 10.0f;

		for (a = 0; a < 3; a++)
		{
			float ax, ay, d;
			vec3_t direction;

			QRE_GizmoAxis (l, a, direction);
			VectorMA (origin, QRE_GIZMO_LEN, direction, tip);
			if (!QRE_WorldToScreen (tip, &ax, &ay))
				continue;

			d = QRE_DistToSegment (mx, my, ox, oy, ax, ay);
			if (d < best)
			{
				best = d;
				axis = a;
			}
		}
	}

	if (axis < 0)
		return false;

	qre.custom_dragging = true;
	qre.custom_drag_dir = false;
	qre.custom_drag_axis = axis;
	qre.custom_drag_index = index;
	QRE_GizmoAxis (l, axis, qre.custom_drag_vector);
	VectorCopy (l->origin, qre.custom_drag_origin);
	qre.custom_drag_mouse[0] = mx;
	qre.custom_drag_mouse[1] = my;
	return true;
}

// The selected axis' screen direction and pixel length for one gizmo origin:
// what the cursor's movement is projected on. A flying drag freezes it at the
// press (see QR_Editor_GizmoPress), because QRE_GizmoFlyFollow turns the camera
// with the light and a live re-projection would feed that rotation back into
// the mapping: the axis' screen length shrinks as the view turns toward it and
// the world-space displacement grows with it, without bound.
static qboolean QRE_GizmoAxisScreen (vec3_t origin, float dir[2], float *pixlen)
{
	vec3_t tip;
	float  ox, oy, ax, ay, dx, dy;

	VectorMA (origin, QRE_GIZMO_LEN, qre.custom_drag_vector, tip);
	if (!QRE_WorldToScreen (origin, &ox, &oy) || !QRE_WorldToScreen (tip, &ax, &ay))
		return false;

	dx = ax - ox;
	dy = ay - oy;
	*pixlen = sqrtf (dx * dx + dy * dy);
	if (*pixlen < 1.0f)
		return false;

	dir[0] = dx / *pixlen;
	dir[1] = dy / *pixlen;
	return true;
}

static void QRE_CustomGizmoMove (float mx, float my)
{
	int                count = 0;
	rt_custom_light_t *lights;
	rt_custom_light_t *l;
	vec3_t             origin;
	float              dirx, diry, pixlen, delta;

	if (!qre.custom_dragging)
		return;

	lights = RT_CustomLights (&count);
	if (qre.custom_drag_index < 0 || qre.custom_drag_index >= count)
		return;

	l = &lights[qre.custom_drag_index];
	VectorCopy (qre.custom_drag_origin, origin);
	if (l->has_offset)
		VectorAdd (origin, l->offset, origin);

	if (qre.custom_drag_dir)
	{
		vec3_t axis, rot, forward, right, up;

		if (mx < 0.0f && !qre.gizmo_fly_drag)
			return;

		delta = (qre.custom_drag_axis == 1 ? my - qre.custom_drag_mouse[1]
		                                    : mx - qre.custom_drag_mouse[0]) * 0.5f;
		VectorCopy (qre.custom_drag_vector, axis);

		AngleVectors (r_refdef.viewangles, forward, right, up);
		if (DotProduct (forward, axis) < 0.0f)
			delta = -delta;

		RotatePointAroundVector (rot, axis, qre.custom_drag_dir_start, fmodf (delta, 360.0f));
		VectorNormalize (rot);
		VectorCopy (rot, l->dir);
		return;
	}

	if (qre.gizmo_fly_drag)
	{
		if (!qre.gizmo_fly_basis)
			return;

		dirx = qre.gizmo_fly_dir[0];
		diry = qre.gizmo_fly_dir[1];
		pixlen = qre.gizmo_fly_len;
	}
	else
	{
		float dir[2];

		if (!QRE_GizmoAxisScreen (origin, dir, &pixlen))
			return;

		dirx = dir[0];
		diry = dir[1];
	}

	if (mx < 0.0f && !qre.gizmo_fly_drag)
		return;

	// how far the cursor moved along the axis' screen direction, in world units
	delta = ((mx - qre.custom_drag_mouse[0]) * dirx + (my - qre.custom_drag_mouse[1]) * diry) /
	        pixlen * QRE_GIZMO_LEN;

	VectorMA (qre.custom_drag_origin, floorf (delta + 0.5f), qre.custom_drag_vector, l->origin);
}

// Called for every SDL event before the engine handles it.
qboolean QR_Editor_GuiProcessEvent (const void *sdl_event)
{
	const SDL_Event *e = (const SDL_Event *)sdl_event;

	if (!qre.active || !qre.panel_open)
		return false;

	// while the console is up the engine owns the input
	if (key_dest != key_game)
		return false;

	// The axis gizmo of the Custom tab: the arrows of the selected custom light
	// are the drag handles, and the panel keeps its own clicks.
	if (qre.mode == QRE_MODE_LIGHT)
	{
		if (!qre.custom_dragging && e->type == SDL_MOUSEBUTTONDOWN &&
		    e->button.button == SDL_BUTTON_LEFT && !QR_GUI_WantsMouse ())
		{
			float gmx = -1.0f, gmy = -1.0f;

			QR_GUI_GetMousePos (&gmx, &gmy);
			if (gmx >= 0.0f && QRE_CustomGizmoBegin (gmx, gmy))
				return true;
		}

		if (qre.custom_dragging && !qre.gizmo_fly_drag)
		{
			if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_FOCUS_LOST)
			{
				QRE_CustomGizmoCancel ();
			}
			if (e->type == SDL_MOUSEMOTION)
			{
				// the bridge owns the cursor position the drag reads: let it see
				// the motion first, then move the light and swallow the event
				float gmx = -1.0f, gmy = -1.0f;

				QR_GUI_ProcessEvent (e);
				QR_GUI_GetMousePos (&gmx, &gmy);
				QRE_CustomGizmoMove (gmx, gmy);
				return true;
			}
			if (e->type == SDL_MOUSEBUTTONUP && e->button.button == SDL_BUTTON_LEFT)
			{
				QR_GUI_ProcessEvent (e);
				qre.custom_dragging = false;
				return true;
			}
		}
	}

	// the console toggle key stays available unless an ImGui text field is
	// editing: the console is the way the editor is driven too
	if ((e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) &&
	    e->key.keysym.scancode == SDL_SCANCODE_GRAVE && !QR_GUI_WantsKeyboard ())
		return false;

	// Tab hands the mouse back to the camera (the flying mode picks with the
	// fire button and flies again); a text field keeps its own Tab
	if (e->type == SDL_KEYDOWN && e->key.keysym.scancode == SDL_SCANCODE_TAB && !QR_GUI_WantsKeyboard ())
	{
		if (!qre.choosing && !qre.reset_prompt && !qre.regen_prompt && !qre.exit_prompt)
			QRE_CursorMode (false);
		return true;
	}

	// ESC dismisses the exit question, or closes the panel, unless an ImGui
	// text field is editing
	if (e->type == SDL_KEYDOWN && e->key.keysym.sym == SDLK_ESCAPE && !QR_GUI_WantsKeyboard ())
	{
		if (qre.choosing)
		{
			QRE_RequestExit ();
		}
		else if (qre.reset_prompt)
		{
			qre.reset_prompt = false;
		}
		else if (qre.regen_prompt)
		{
			qre.regen_prompt = false;
		}
		else if (qre.exit_prompt)
		{
			const qboolean return_to_fly = qre.prompt_from_flying;

			qre.exit_prompt = false; // back to editing
			qre.prompt_from_flying = false;
			if (return_to_fly)
				QRE_ClosePanel ();
		}
		else
			QRE_ClosePanel ();
		return true;
	}

	return QR_GUI_ProcessEvent (sdl_event) ? true : false;
}

qboolean QR_Editor_TextEntryActive (void)
{
	// while the panel is open SDL text input must stay on for ImGui fields
	return qre.active && qre.panel_open;
}

// ---------------------------------------------------------------------------
// Apply / Cancel / Exit
// ---------------------------------------------------------------------------

static void QRE_ClosePanel (void)
{
	if (!qre.panel_open)
		return;

	// a gizmo drag can be in flight when the panel opens over it (Tab is not
	// blocked while dragging): closing the panel is a cancel, so the light
	// returns to where it was, direction included
	QRE_CustomGizmoCancel ();
	QRE_TextureErrorClear ();
	qre.texture_browser_open = false;
	qre.prompt_from_flying = false;

	qre.panel_open = false;

	QR_GUI_ClearInputState ();
	if (key_dest == key_game)
		IN_Activate ();
	SDL_ShowCursor (SDL_ENABLE);
	QR_GUI_SetMouseCursor (0);
}

static void QRE_Apply (void)
{
	const qboolean light = (qre.mode == QRE_MODE_LIGHT) ? true : false;
	qboolean       custom_dirty;
	qboolean       globals;
	qboolean       session;
	int            write_res;

	if (Tasks_IsWorker ())
	{
		qre_actions.apply = true;
		return;
	}

	// the live cvars belong to the scope they were edited in, so the writer
	// knows what the level's own set now is
	if (light)
		RT_SkySettings_CaptureScope ();

	custom_dirty = light ? (QRE_CustomTouched () || qre.force_write) : false;
	globals = light ? (QRE_GlobalsTouched () || QRE_SkyGlobalTouched ()) : QRE_WaterTouched ();

	write_res = QRE_WriteSession ();
	if (write_res == QRE_WRITE_ERROR)
	{
		QRE_Notify ("the session could not be written");
		return;
	}

	session = (write_res == QRE_WRITE_WROTE) ? true : false;

	if (!session && !globals)
	{
		QRE_Notify ("nothing to save yet");
		return;
	}

	if (globals)
	{
		Host_WriteConfiguration ();
		qre.applied_wrote_config = true;
	}

	qre.has_applied = true;

	if (light)
	{
		if (custom_dirty)
			qre.force_write = true;
		qre.applied_light_touched_count = qre.light_touched_count;
		QRE_TakeLightSnapshot (false);   // update applied checkpoint; keep disk baseline
		QRE_TakeGlobalsSnapshot (false); // update applied checkpoint; keep disk baseline
		RT_SkySettings_CheckpointSession ();

		if (session)
			QRE_Notify ("session written to qray.lights.editor.yaml");
		if (globals)
			QRE_Notify ("global settings written to the config");
		return;
	}

	qre.applied_touched_count = qre.touched_count;
	QRE_TakeSnapshot (false);      // update applied checkpoint; keep disk baseline
	QRE_TakeWaterSnapshot (false); // update applied checkpoint; keep disk baseline
	if (session)
		QRE_Notify ("session written to qray.materials.editor.yaml");
	if (globals)
		QRE_Notify ("settings written to the config");
}

static void QRE_Cancel (void)
{
	if (Tasks_IsWorker ())
	{
		qre_actions.cancel = true;
		return;
	}

	if (qre.mode == QRE_MODE_LIGHT)
	{
		// the light uploads read the live lists every frame, so putting the
		// applied checkpoint back is enough; the fog goes back through the fog
		// command and Cvar_SetROM
		QRE_RestoreLightSnapshot (false);

		if (qre.has_applied)
		{
			RT_SkySettings_RestoreCheckpoint ();
			qre.sky_global = !RT_SkySettings_IsLevelScope ();
			qre.light_touched_count = qre.applied_light_touched_count;
			qre.dirty_count = 0;
			memset (qre.dirty_full, 0, sizeof (qre.dirty_full));
			memset (qre.dirty_light, 0, sizeof (qre.dirty_light));
			QRE_Notify ("reverted to last Save (Exit -> No discards all changes)");
		}
		else
		{
			RT_SkySettings_EndSession ();
			qre.sky_global = RT_SkySettings_LevelHasBlock () ? false : true;
			RT_SkySettings_SetScopeNoCapture (!qre.sky_global);
			RT_SkySettings_BeginSession ();

			remove (qre.editor_file);
			QRE_ClearSessionState ();

			QRE_Notify ("light overrides, custom lights, fog and global settings reverted");
		}
		return;
	}

	QRE_RestoreSnapshot (false);
	QRE_ReapplyTouched (); // put the checkpoint/yaml values back on screen
	QRE_WaterRestore (false);

	qre.tmp_appended = false;

	// the restored lists may no longer contain the edited materials:
	// rebuild the group (a picked texture without a material goes back to the
	// detached defaults)
	if (qre.pick_glt)
	{
		char texname[MAX_QPATH];
		char *dot;

		RT_MAT_NormalizeName (qre.pick_glt->name, texname, sizeof (texname));
		dot = strrchr (texname, '.');
		if (dot && !strchr (dot, ':'))
			*dot = '\0';
		q_strlcpy (qre.pick_name, texname, sizeof (qre.pick_name));
		QRE_ResolveGroup (texname);
	}
	else if (qre.pick_name[0])
	{
		QRE_ResolveGroup (qre.pick_name);
	}

	if (qre.has_applied)
	{
		qre.touched_count = qre.applied_touched_count;
		QRE_Notify ("reverted to last Save (Exit -> No discards all changes)");
	}
	else
	{
		// nothing is pending after a cancel: the session files go away, so Exit
		// goes back to the chooser instead of asking to save them
		remove (qre.editor_file);
		QRE_ClearSessionState ();

		QRE_Notify ("materials and water settings reverted to the values from qray.materials.yaml and the config");
	}
}

// ---------------------------------------------------------------------------
// Saving qray.materials.yaml
// ---------------------------------------------------------------------------

// Written to the top of qray.materials.yaml. Kept in sync with the header
// of renderer/Source/materials.yaml, which documents the accepted keys.
static const char *qre_yaml_header =
	"# Global material definitions for the qray ray-traced renderer.\n"
	"# `is_light: true` marks a surface whose luma casts light: a static surface\n"
	"# (textures/*) or an alias model builds an emissive area light from its own\n"
	"# geometry (a model also needs an emissive mask), and a sprite lights from\n"
	"# `light_color` as a point light.\n"
	"#\n"
	"# `light_brightness` (default 1) scales the cast light: any positive value\n"
	"# keeps it, 0 turns the cast light off while the glow stays, and\n"
	"# `is_light: false` leaves the surface glowing without lighting the scene.\n"
	"#\n"
	"# Emissive masks can be authored two ways:\n"
	"#   * `texture_emissive: textures/foo_luma.png` -- a hand-painted mask file:\n"
	"#     its pixels' luminance is the emission. Most precise; keeps the mask\n"
	"#     independent of the diffuse art. `emissive_factor` (default 1) scales\n"
	"#     this mask's emission and `luma_blend` composites its glow (see\n"
	"#     below).\n"
	"#   * `luma:` -- no mask file: each block below matches its own\n"
	"#     color against the base texture, so only pixels close to it glow. A\n"
	"#     block carries its color and its own tone controls:\n"
	"#         luma:\n"
	"#           - color: ff0000          # rrggbb\n"
	"#             threshold: 0.02        # 0..1 color-cube distance / sqrt(3)\n"
	"#             feather: 2             # pixels of outward edge softening\n"
	"#             emissive_factor: 1     # scales this block's glow (0..5)\n"
	"#             blend: screen          # cvar | off | normal | screen |\n"
	"#                                    # overlay | hard light | color dodge\n"
	"#     The synthesized mask is white where the pixel matches the color\n"
	"#     exactly and decays exponentially to black towards the threshold, so the\n"
	"#     glow fades out softly instead of ending in a hard edge; the feather\n"
	"#     extends that edge outward without comparing colors, and the pixels\n"
	"#     the threshold selected keep their value. Up to ten\n"
	"#     blocks may share one texture; a pixel glows when any of them matches\n"
	"#     it, and the block whose color is nearest supplies its blend mode.\n"
	"#     A block may carry `polygon: \"u,v u,v ...\"` (up to sixteen UV points,\n"
	"#     0..1) instead of a color: the pixels inside the polygon glow, so the\n"
	"#     mask follows the shape drawn on the texture; `threshold` does not\n"
	"#     apply, `feather`, `emissive_factor` and `blend` do.\n"
	"#     `emissive_factor` scales the result. Combine with `is_light: true`\n"
	"#     to also cast light (otherwise the surface only glows):\n"
	"#     e.g.  - name: textures/foo\n"
	"#             luma:\n"
	"#               - color: ff0000\n"
	"#                 threshold: 0.02\n"
	"#                 feather: 3\n"
	"#                 emissive_factor: 2\n"
	"#                 blend: screen\n"
	"#             is_light: true\n"
	"# The single-color form (`luma: ff0000,00ff00`) and the material-level\n"
	"# `luma_threshold`/`luma_feather` are still read: a block without its own\n"
	"# controls inherits them, and the old `color_emissive*` keys still load as\n"
	"# aliases.\n"
	"# Precedence: an authored `texture_emissive` always wins -- while the key is\n"
	"# present in an entry, `luma` in that same entry is ignored\n"
	"# entirely (even if the luma file fails to load, which is reported at\n"
	"# startup). The classic fullbright mask is merged rather than replaced, so\n"
	"# its pixels emit in addition to the luma mask.\n"
	"#\n"
	"# `luma_blend: screen` (or a number) overrides the global `rt_emis_blend`\n"
	"# cvar for the emission that has no block of its own (a texture_emissive\n"
	"# mask); a color block's own `blend` wins for its pixels. The names are what\n"
	"# the shader does:\n"
	"#   0 - off: emission is not composited at all\n"
	"#   1 - normal: emission is used as coverage (this is the cvar default)\n"
	"#   2 - screen: added on top of the image (brightest, keeps saturation)\n"
	"#   3 - overlay: the overlay formula, driven by the underlying base color\n"
	"#   4 - hard light: the same formula, driven by the emission color\n"
	"#   5 - color dodge: base divided by the inverted emission (brightens)\n"
	"# Intended for emissive *mirrored* surfaces (stained glass, lit windows):\n"
	"# they read as washed out in the default mode, while the additive mode keeps\n"
	"# them bright and saturated.\n"
	"#     e.g.  - name: textures/window01_1\n"
	"#             mirror: true\n"
	"#             luma_blend: screen\n"
	"#\n"
	"# `light_focus` (degrees, 0..90) confines the light a material casts to a\n"
	"# cone around its normal: full brightness up to the angle, nothing beyond.\n"
	"# No key keeps the default wide lobe; under a projector it is 45 degrees.\n"
	"# `light_focus_soft` (degrees, absolute) is the width of the cone's soft\n"
	"# edge: brightness holds to `light_focus - light_focus_soft` and then\n"
	"# falls smoothly (smoothstep squared) to zero at the focus angle, so the edge\n"
	"# always grows inward from it. No key uses 45 degrees under a projector and a\n"
	"# tenth of the focus angle otherwise; 0 is a nearly hard edge.\n"
	"# `light_projector: true` routes the light into the material's emissive\n"
	"# mask instead of dimming it -- a gobo: the mask is read along the direction\n"
	"# of each point it lights, over the same cone (`light_focus`; no key = 45\n"
	"# degrees), and `light_focus_soft` also blurs the projected pattern (the\n"
	"# mask is read from a blurrier mip as the edge grows).\n"
	"# `light_shafts: true` draws this surface's light as volumetric shafts in\n"
	"# the air; it needs `is_light` and follows the light's whole emitting area\n"
	"# and its cone (`light_focus`, or a hemisphere when none is authored).\n"
	"#     e.g.  - name: textures/window1_2\n"
	"#             light_focus: 45\n"
	"#             light_focus_soft: 8\n"
	"#             light_projector: true\n"
	"#\n"
	"# `texture_overlay: textures/foo_grunge.png` paints over the base texture:\n"
	"# its RGB lands where its alpha is set, while `base_factor` still dims or\n"
	"# lifts the base underneath. The overlay's alpha is only the paint's\n"
	"# coverage -- the surface's own alpha, `alpha_test` cutouts and engine\n"
	"# transparency keep reading the base texture. Non-glass and rasterized\n"
	"# surfaces use a baked albedo composite. On traced `material_glass` the\n"
	"# overlay is a separate matte surface: RGB is its reflectance and alpha\n"
	"# is its coverage. The sun, up to 16 cluster lights and environment\n"
	"# ambient shade the paint independently of the background. It is alpha-blended after glass\n"
	"# reconstruction, without switching depth or normals between frames. Shadow\n"
	"# rays pass only the uncovered fraction of the glass transmission. A file\n"
	"# whose alpha is everywhere zero paints nothing (and is reported): the RGB\n"
	"# alone is not a mask. A developer texture override (`mat/`) replaces the\n"
	"# base albedo file when the material is created; traced glass paint is\n"
	"# separate and is not replaced by that override.\n"
	"#\n"
	"# `texture_scale_u`/`texture_scale_v` (0.05..16, default 1) and\n"
	"# `texture_offset_u`/`texture_offset_v` (-8..8, default 0) transform the\n"
	"# surface's texture coordinates for *all* of the material's maps at once,\n"
	"# so an overlay stays aligned with the base: the scale sets how many\n"
	"# texture repeats fit across the surface and the offset slides the mapping.\n"
	"# The transform is baked into the uploaded geometry (traced and rasterized\n"
	"# alike), so an edit lands on the next full static re-submit; warped\n"
	"# surfaces keep their own animation.\n"
	"#\n"
	"# `material_glass: true` turns the surface into a pane of glass: the traced\n"
	"# path reflects it with a Fresnel term and bends the rays through it, tinting\n"
	"# what passes with the base texture. `glass_ior` (1..5; 0 keeps the global\n"
	"# `rt_refr_glass`, 1.52) is how hard it bends and how bright the grazing\n"
	"# reflection is, and `glass_thickness` (world units, default 2; 0 is an\n"
	"# infinitely thin pane) is where the transmitted ray leaves the far face.\n"
	"# A flat pane only shifts what is behind it: the shift grows with the angle\n"
	"# to the pane and with the thickness, is zero straight through the pane and\n"
	"# zero against the sky, and the default 2 is subtle -- 8..16 is where it\n"
	"# reads. Where the pane meets a wall closer than its thickness, the shift\n"
	"# stops at the wall instead of tearing a hole through it. The light path\n"
	"# shifts the same way, so it moves the edges of a lit\n"
	"# patch and of a shadow cast through the pane; `rt_glass_shadows 0` passes\n"
	"# the light through untinted and straight instead. `transparency` (0..1,\n"
	"# default 1) is how much light the pane passes and how much its texture\n"
	"# absorbs: 1 passes the image with the glass colour alone, lower values dim\n"
	"# it and absorb it per channel towards the diffuse texture, and 0 blocks the\n"
	"# transmission entirely. `glass_color` (rrggbb, default white) is the colour\n"
	"# multiplied into the transmitted view and the light that crosses the pane,\n"
	"# so a red pane passes -- and shadows -- red. Transparency applies per pixel\n"
	"# at once, while\n"
	"# `glass_ior`/`glass_thickness`/`glass_color` ride the uploaded geometry and\n"
	"# take effect on the next full static re-submit (the material editor asks\n"
	"# for one).\n"
	"# These are material keys, not console commands; `rt_reflrefr_depth 0`\n"
	"# drops the view shift. Glass wins over `mirror` (a mirrored window can\n"
	"# simply be ticked); an `alpha_test` cutout survives it -- the holes pass\n"
	"# the rays and the solid texels still refract. Water, lava and portals keep\n"
	"# their handling.\n"
	"#     e.g.  - name: textures/window01_1\n"
	"#             material_glass: true\n"
	"#             transparency: 0.8\n"
	"#             glass_ior: 1.52\n"
	"#             glass_thickness: 2\n"
	"#             glass_color: 88ccff\n"
	"#\n"
	"# `material_water: true` turns the surface into a liquid volume instead: the\n"
	"# traced path refracts it with `rt_refr_water` and bends it with the waves\n"
	"# and absorption of the Water / Acid settings, while the surface's own\n"
	"# texture supplies the albedo. The glass keys above do not apply, and a\n"
	"# material that asks for both is glass. Wins over `mirror` like glass does.\n"
	"#     e.g.  - name: textures/pool01\n"
	"#             material_water: true\n";

static void QRE_WriteColor (FILE *f, const char *key, const vec3_t rgb)
{
	fprintf (f, "    %s: %02x%02x%02x\n", key,
	         (int)(rgb[0] * 255.0f + 0.5f) & 0xff,
	         (int)(rgb[1] * 255.0f + 0.5f) & 0xff,
	         (int)(rgb[2] * 255.0f + 0.5f) & 0xff);
}

// The emissive blocks, one YAML mapping each: the color a block matches (or
// the polygon that selects its pixels) and the tone controls that work for it
// alone.
static void QRE_WriteEmissiveBlocks (FILE *f, const rt_material_t *m)
{
	int i;

	fprintf (f, "    luma:\n");
	for (i = 0; i < m->color_emissive_count; i++)
	{
		const rt_emissive_t *b = &m->color_emissive[i];

		if (b->poly_count >= 3)
		{
			int p;

			fprintf (f, "      - polygon:");
			for (p = 0; p < b->poly_count; p++)
				fprintf (f, " %.4f,%.4f", b->poly_uv[p][0], b->poly_uv[p][1]);
			fprintf (f, "\n");
		}
		else
		{
			fprintf (f, "      - color: %02x%02x%02x\n",
			         (int)(b->color[0] * 255.0f + 0.5f) & 0xff,
			         (int)(b->color[1] * 255.0f + 0.5f) & 0xff,
			         (int)(b->color[2] * 255.0f + 0.5f) & 0xff);
			fprintf (f, "        threshold: %.6g\n", b->threshold);
		}
		fprintf (f, "        feather: %.6g\n", b->feather);
		fprintf (f, "        emissive_factor: %.6g\n", b->factor);
		fprintf (f, "        blend: %s\n", RT_MAT_EmissiveBlendName (b->blend));
	}
}

static void QRE_WriteFloatLine (FILE *f, const char *key, float value)
{
	char line[96];

	q_snprintf (line, sizeof (line), "    %s: %.6g\n", key, value);
	fputs (line, f);
}

static void QRE_WriteSssBlocks (FILE *f, const rt_material_t *m)
{
	char line[96];

	fputs ("    sss:\n", f);
	for (int i = 0; i < m->sss_block_count; i++)
	{
		const rt_sss_block_t *b = &m->sss_blocks[i];

		if (b->poly_count >= 3)
		{
			fputs ("      - polygon:", f);
			for (int p = 0; p < b->poly_count; p++)
			{
				q_snprintf (line, sizeof (line), " %.4f,%.4f", b->poly_uv[p][0], b->poly_uv[p][1]);
				fputs (line, f);
			}
			fputs ("\n", f);
		}
		else
		{
			q_snprintf (line, sizeof (line), "      - color: %02x%02x%02x\n",
			            (int)(b->color[0] * 255.0f + 0.5f) & 0xff,
			            (int)(b->color[1] * 255.0f + 0.5f) & 0xff,
			            (int)(b->color[2] * 255.0f + 0.5f) & 0xff);
			fputs (line, f);
			q_snprintf (line, sizeof (line), "        threshold: %.6g\n", b->threshold);
			fputs (line, f);
		}
		q_snprintf (line, sizeof (line), "        feather: %.6g\n", b->feather);
		fputs (line, f);
		q_snprintf (line, sizeof (line), "        factor: %.6g\n", b->factor);
		fputs (line, f);
	}
}

static qboolean QRE_HasCustomSssColor (const rt_material_t *m)
{
	return m->sss_color[0] != 1.0f || m->sss_color[1] != 0.35f || m->sss_color[2] != 0.2f;
}

static void QRE_WriteSssFields (FILE *f, const rt_material_t *m)
{
	const qboolean has_blocks = m->has_sss_blocks && m->sss_block_count > 0;
	const qboolean active_sss = m->sss_strength > 0.0f;

	if (m->filename_sss[0])
	{
		char line[MAX_QPATH + 32];

		q_snprintf (line, sizeof (line), "    texture_sss: %s\n", m->filename_sss);
		fputs (line, f);
	}
	if (active_sss || m->has_sss_strength || m->filename_sss[0] != '\0' || has_blocks)
		QRE_WriteFloatLine (f, "sss_strength", m->sss_strength);
	if (m->sss_radius != 0.02f || active_sss)
		QRE_WriteFloatLine (f, "sss_radius", m->sss_radius);
	if (QRE_HasCustomSssColor (m) || active_sss)
		QRE_WriteColor (f, "sss_color", m->sss_color);
	if (has_blocks)
		QRE_WriteSssBlocks (f, m);
	if (m->sss_threshold != 0.02f)
		QRE_WriteFloatLine (f, "sss_threshold", m->sss_threshold);
	if (m->sss_feather != 0.0f)
		QRE_WriteFloatLine (f, "sss_feather", m->sss_feather);
}

static void QRE_WriteLightShaftFields (FILE *f, const rt_material_t *m)
{
	if (m->light_shafts)
		fputs ("    light_shafts: true\n", f);
	if (m->light_shafts_power != 1.0f)
		QRE_WriteFloatLine (f, "light_shafts_power", m->light_shafts_power);
	if (m->light_shafts_distance > 0.0f)
		QRE_WriteFloatLine (f, "light_shafts_distance", m->light_shafts_distance);
	if (m->light_shafts_falloff != 1.0f)
		QRE_WriteFloatLine (f, "light_shafts_falloff", m->light_shafts_falloff);
}

static void QRE_WritePomAndSectionToggles (FILE *f, const rt_material_t *m)
{
	if (m->filename_height[0])
	{
		char line[MAX_QPATH + 32];

		q_snprintf (line, sizeof (line), "    texture_height: %s\n", m->filename_height);
		fputs (line, f);
	}
	if (m->parallax_scale > 0.0f)
		QRE_WriteFloatLine (f, "parallax_scale", m->parallax_scale);
	if (!m->emissive_enabled)
		fputs ("    emissive_enabled: false\n", f);
	if (!m->gloss_enabled)
		fputs ("    gloss_enabled: false\n", f);
	if (!m->sss_enabled)
		fputs ("    sss_enabled: false\n", f);
}

// Writes one material entry. Only values that differ from the defaults are
// emitted (plus texture paths and color flags), so the file stays readable and
// matches the style it was loaded from.
static void QRE_WriteMaterial (FILE *f, const rt_material_t *m)
{
	fprintf (f, "  - name: %s\n", m->name);
	if (m->filename_base[0])
		fprintf (f, "    texture_base: %s\n", m->filename_base);
	if (m->filename_normals[0])
		fprintf (f, "    texture_normals: %s\n", m->filename_normals);
	if (m->filename_emissive[0])
		fprintf (f, "    texture_emissive: %s\n", m->filename_emissive);
	if (m->filename_overlay[0])
		fprintf (f, "    texture_overlay: %s\n", m->filename_overlay);
	if (m->filename_gloss[0])
		fprintf (f, "    texture_gloss: %s\n", m->filename_gloss);
	if (m->texture_scale_u != 1.0f)
		fprintf (f, "    texture_scale_u: %.6g\n", m->texture_scale_u);
	if (m->texture_scale_v != 1.0f)
		fprintf (f, "    texture_scale_v: %.6g\n", m->texture_scale_v);
	if (m->texture_offset_u != 0.0f)
		fprintf (f, "    texture_offset_u: %.6g\n", m->texture_offset_u);
	if (m->texture_offset_v != 0.0f)
		fprintf (f, "    texture_offset_v: %.6g\n", m->texture_offset_v);
	if (m->bump_scale != 1.0f)
		fprintf (f, "    bump_scale: %.6g\n", m->bump_scale);
	// mirror forces roughness_override to 0; the synthesis gives it the last
	// word, so the dead override is not perpetuated by a save
	if ((!m->mirror || m->material_glass || m->material_water) && m->has_roughness_override)
		fprintf (f, "    roughness_override: %.6g\n", m->roughness_override);
	if (m->has_metalness_factor)
		fprintf (f, "    metalness_factor: %.6g\n", m->metalness_factor);
	if (m->metalness_from_normal_alpha)
		fprintf (f, "    metalness_from_normal_alpha: true\n");
	if (m->emissive_factor != 1.0f)
		fprintf (f, "    emissive_factor: %.6g\n", m->emissive_factor);
	if (m->emissive_blend >= 0)
		fprintf (f, "    luma_blend: %s\n", RT_MAT_EmissiveBlendName (m->emissive_blend));
	if (m->base_factor != 1.0f)
		fprintf (f, "    base_factor: %.6g\n", m->base_factor);
	if (m->is_light)
		fprintf (f, "    is_light: true\n");
	if (m->light_styles)
		fprintf (f, "    light_styles: true\n");
	if (m->has_color_emissive && m->color_emissive_count > 0)
		QRE_WriteEmissiveBlocks (f, m);
	// the material-level fallbacks of the legacy luma keys and the (engine-dead)
	// up-offset the parser still reads: written when authored so a touched block
	// does not lose them to the merge
	if (m->color_emissive_threshold != 0.02f)
		fprintf (f, "    luma_threshold: %.6g\n", m->color_emissive_threshold);
	if (m->color_emissive_feather != 0.0f)
		fprintf (f, "    luma_feather: %.6g\n", m->color_emissive_feather);
	if (m->has_light_color)
		QRE_WriteColor (f, "light_color", m->light_color);
	if (m->light_brightness != 1.0f)
		fprintf (f, "    light_brightness: %.6g\n", m->light_brightness);
	if (m->light_upoffset != 0.0f)
		fprintf (f, "    light_upoffset: %.6g\n", m->light_upoffset);
	if (m->emissive_focus > 0.0f)
		fprintf (f, "    light_focus: %.6g\n", m->emissive_focus);
	if (m->emissive_focus_soft >= 0.0f)
		fprintf (f, "    light_focus_soft: %.6g\n", m->emissive_focus_soft);
	if (m->emissive_projector)
		fprintf (f, "    light_projector: true\n");
	QRE_WriteLightShaftFields (f, m);
	if (m->mirror)
		fprintf (f, "    mirror: true\n");
	if (m->material_glass)
		fprintf (f, "    material_glass: true\n");
	if (m->material_water)
		fprintf (f, "    material_water: true\n");
	if (m->material_glass && m->transparency != 1.0f)
		fprintf (f, "    transparency: %.6g\n", m->transparency);
	if (m->material_glass && m->glass_ior > 0.0f)
		fprintf (f, "    glass_ior: %.6g\n", m->glass_ior);
	if (m->material_glass && m->glass_thickness != 2.0f)
		fprintf (f, "    glass_thickness: %.6g\n", m->glass_thickness);
	if (m->material_glass &&
	    (m->glass_color[0] != 1.0f || m->glass_color[1] != 1.0f || m->glass_color[2] != 1.0f))
		QRE_WriteColor (f, "glass_color", m->glass_color);
	QRE_WritePomAndSectionToggles (f, m);
	QRE_WriteSssFields (f, m);
	if (m->exact_normals)
		fprintf (f, "    exact_normals: true\n");
	if (m->force_rasterize)
		fprintf (f, "    force_rasterize: true\n");
	if (m->alpha_test)
		fprintf (f, "    alpha_test: true\n");
}

static qboolean QRE_FileExists (const char *path)
{
	FILE *f = fopen (path, "rb");

	if (!f)
		return false;
	fclose (f);
	return true;
}

static qboolean QRE_CopyFile (const char *from, const char *to)
{
	FILE    *in = fopen (from, "rb");
	FILE    *out;
	char     tmp[MAX_OSPATH + 8];
	char     buf[8192];
	size_t   n;
	qboolean ok = true;

	if (!in)
		return false;

	// The target is written through a temporary file and moved over it, so a
	// failure (or a dying process) leaves the previous generation intact
	// instead of a truncated file.
	q_snprintf (tmp, sizeof (tmp), "%s.tmp", to);

	out = fopen (tmp, "wb");
	if (!out)
	{
		fclose (in);
		return false;
	}

	while ((n = fread (buf, 1, sizeof (buf), in)) > 0)
	{
		if (fwrite (buf, 1, n, out) != n)
		{
			ok = false;
			break;
		}
	}
	if (ferror (in))
		ok = false;

	fclose (in);
	if (fflush (out) != 0 || ferror (out))
		ok = false;
	if (fclose (out) != 0) // a deferred write error can surface only here
		ok = false;

	if (!ok)
	{
		remove (tmp);
		return false;
	}

#ifdef _WIN32
	if (!MoveFileExA (tmp, to, MOVEFILE_REPLACE_EXISTING))
	{
		Con_DPrintf ("qr editor: cannot replace %s (%lu)\n", to, (unsigned long)GetLastError ());
		remove (tmp);
		return false;
	}
#else
	if (rename (tmp, to) != 0)
	{
		Con_DPrintf ("qr editor: cannot replace %s (%s)\n", to, strerror (errno));
		remove (tmp);
		return false;
	}
#endif

	return true;
}

// The names the target qray.materials.yaml already carries: the session file is
// what replaces that file when it is saved, so those entries have to be written
// back (with their live, possibly edited values) or the save would drop them.
#define QRE_SESSION_NAMES_MAX 1024

// The touched entry of the current mode, written in the file's own format. A
// name the loader cannot resolve any more is not written at all.
static qboolean QRE_SessionEntryResolves (const char *name)
{
	if (qre.mode == QRE_MODE_LIGHT)
		return RT_LIGHT_HasFields (RT_LIGHT_Find (name)) ? true : false;
	return RT_MAT_Find (name) != NULL;
}

static void QRE_SessionWriteEntry (FILE *f, const char *name)
{
	if (qre.mode == QRE_MODE_LIGHT)
	{
		const rt_light_t *l = RT_LIGHT_Find (name);

		if (l)
			RT_LIGHT_WriteEntry (f, l);
	}
	else
	{
		const rt_material_t *m = RT_MAT_Find (name);

		if (m)
			QRE_WriteMaterial (f, m);
	}
}

// Creates every missing component of a directory path, without ending the game
// when one of them cannot be made: a save that cannot reach its directory reports
// the path and keeps the session. Sys_mkdir stays fatal for the directories the
// game cannot run without; a mod's own folder an editor save writes into is not
// one of them.
static qboolean QRE_CreateDir (const char *path)
{
	char  buf[MAX_OSPATH];
	char *ofs;

	q_strlcpy (buf, path, sizeof (buf));

	for (ofs = buf + 1; *ofs; ofs++)
	{
		if (*ofs == '/' || *ofs == '\\')
		{
			*ofs = '\0';
			if (!Sys_TryMkdir (buf))
				return false;
			*ofs = '/';
		}
	}

	return Sys_TryMkdir (buf);
}

// Parses the scalar value after "name:" on a YAML line, stripping optional
// single or double quotes (and unquoted inline comments) and lowercasing it.
static void QRE_ParseYamlNameValue (const char *p, char *out, size_t outsize)
{
	const char *e;
	size_t      n;

	if (!out || outsize == 0)
		return;
	out[0] = '\0';
	if (!p)
		return;

	while (*p == ' ' || *p == '\t')
		p++;

	if (*p == '"' || *p == '\'')
	{
		const char quote = *p++;

		e = p;
		while (*e && *e != quote && *e != '\r' && *e != '\n')
			e++;
	}
	else
	{
		e = p;
		while (*e && *e != '\r' && *e != '\n' && *e != ' ' && *e != '\t' && *e != '#')
			e++;
	}

	n = (size_t)(e - p);
	if (n >= outsize)
		n = outsize - 1;
	memcpy (out, p, n);
	out[n] = '\0';
	q_strlwr (out);
}

static char *QRE_SkipUtf8Bom (char *s)
{
	if ((unsigned char)s[0] == 0xEF &&
	    (unsigned char)s[1] == 0xBB &&
	    (unsigned char)s[2] == 0xBF)
		return s + 3;
	return s;
}

static void QRE_FputsTrack (const char *s, FILE *out, int *last_char)
{
	size_t len = strlen (s);

	fputs (s, out);
	if (last_char && len > 0)
		*last_char = (unsigned char)s[len - 1];
}

// Writes the materials session file: the target file's own text with the blocks
// of the touched entries replaced, so comments, formatting and keys the loader
// does not understand survive a save. Entries the target does not carry are
// appended; a target that does not exist gets the standard header. Apply writes
// it, Save copies it over the target, Discard deletes it.
static int QRE_WriteMergedSession (char (*touched)[MAX_QPATH], int touched_count)
{
	FILE    *in;
	FILE    *out;
	char     line[2048];
	char     written[QRE_TOUCHED_MAX];
	qboolean skipping = false;
	qboolean wrote = false;
	qboolean had_root = false;
	int      last_char = '\n';
	int      i;

	if (touched_count <= 0 || touched_count > QRE_TOUCHED_MAX)
		return QRE_WRITE_EMPTY;

	memset (written, 0, sizeof (written));

	if (!QRE_CreateDir (com_gamedir))
	{
		QRE_Notify ("cannot create %s", com_gamedir);
		return QRE_WRITE_ERROR;
	}

	in = fopen (qre.target_file, "r");
	out = fopen (qre.editor_file, "w");
	if (!out)
	{
		if (in)
			fclose (in);
		QRE_Notify ("cannot write %s", qre.editor_file);
		return QRE_WRITE_ERROR;
	}

	if (!in)
	{
		// a target that does not exist yet: the standard header and the list key
		const qboolean light = (qre.mode == QRE_MODE_LIGHT);

		fprintf (out, "%s", light ? RT_LIGHT_Header () : qre_yaml_header);
		fprintf (out, "%s\n", light ? "qray_lights:" : "qray_materials:");
		had_root = true;
		last_char = '\n';
	}
	else
	{
		qboolean first_line = true;

		while (fgets (line, sizeof (line), in))
		{
			char *start = first_line ? QRE_SkipUtf8Bom (line) : line;
			char *p = start;
			char  name[MAX_QPATH];

			first_line = false;

			while (*p == ' ' || *p == '\t')
				p++;

			if (!strncmp (p, "- name:", 7))
			{
				QRE_ParseYamlNameValue (p + 7, name, sizeof (name));

				skipping = false;
				for (i = 0; i < touched_count; i++)
				{
					if (!q_strcasecmp (touched[i], name))
					{
						if (written[i])
						{
							skipping = true;
							break;
						}
						if (QRE_SessionEntryResolves (name))
						{
							if (last_char != '\n')
							{
								fputc ('\n', out);
								last_char = '\n';
							}
							QRE_SessionWriteEntry (out, name);
							written[i] = 1;
							skipping = true;
							wrote = true;
							last_char = '\n';
							break;
						}
					}
				}
				if (skipping)
					continue;
			}
			else if (skipping && (start[0] == ' ' || start[0] == '\t' || start[0] == '\r' || start[0] == '\n'))
			{
				continue; // the body of the block that was replaced
			}
			else
			{
				skipping = false;
			}

			if (start[0] != ' ' && start[0] != '\t')
			{
				if (!strncmp (start, "qray_materials:", 15) || !strncmp (start, "qray_lights:", 12))
				{
					had_root = true;
				}
				else if (!strncmp (start, "materials:", 10))
				{
					QRE_FputsTrack ("qray_materials:\n", out, &last_char); // migrate the old root key
					had_root = true;
					continue;
				}
				else if (!strncmp (start, "lights:", 7))
				{
					QRE_FputsTrack ("qray_lights:\n", out, &last_char); // migrate the old root key
					had_root = true;
					continue;
				}
			}

			QRE_FputsTrack (line, out, &last_char);
		}
		fclose (in);
	}

	// the touched entries the target did not carry
	for (i = 0; i < touched_count; i++)
	{
		if (!written[i] && QRE_SessionEntryResolves (touched[i]))
		{
			if (last_char != '\n')
			{
				fputc ('\n', out);
				last_char = '\n';
			}
			if (!had_root)
			{
				const qboolean light = (qre.mode == QRE_MODE_LIGHT);

				fprintf (out, "%s\n", light ? "qray_lights:" : "qray_materials:");
				had_root = true;
				last_char = '\n';
			}
			QRE_SessionWriteEntry (out, touched[i]);
			last_char = '\n';
			wrote = true;
		}
	}

	if (!wrote)
	{
		fclose (out);
		remove (qre.editor_file); // an empty session is no session
		return QRE_WRITE_EMPTY;
	}

	if (ferror (out) || fflush (out) != 0)
	{
		QRE_Notify ("write error in %s", qre.editor_file);
		fclose (out);
		remove (qre.editor_file);
		return QRE_WRITE_ERROR;
	}
	fclose (out);

	Con_Printf ("qr editor: session written to %s\n", qre.editor_file);
	return QRE_WRITE_WROTE;
}

static void QRE_CustomWriteLocalVolumes (FILE *out)
{
	int  local_count = RT_LightVolumeLocalCount ();
	char line[160];

	if (local_count > 0)
	{
		fputs ("  local_volumes:\n", out);
		for (int i = 0; i < local_count; i++)
		{
			const rt_light_volume_local_t *lv = RT_LightVolumeLocalGet (i);
			if (lv == NULL)
				continue;
			q_snprintf (line, sizeof (line), "    - origin: %.6g %.6g %.6g\n",
			            lv->origin[0], lv->origin[1], lv->origin[2]);
			fputs (line, out);
			q_snprintf (line, sizeof (line), "      half_extents: %.6g %.6g %.6g\n",
			            lv->half_extents[0], lv->half_extents[1], lv->half_extents[2]);
			fputs (line, out);
		}
	}
	else if (RT_LightVolumeLocalHasSavedBlock ())
	{
		fputs ("  local_volumes: []\n", out);
	}
}

// The current level's section: the fog that is in effect and the live custom
// lights, in the form RT_CustomLightsParse reads back (the key is the map's own
// level name).
static void QRE_CustomWriteLevel (FILE *out, const char *level)
{
	int                count = 0;
	rt_custom_light_t *lights = RT_CustomLights (&count);
	rt_custom_fog_t    fog = { 0 };
	float              color[4];
	char               line[256];
	int                i;

	q_snprintf (line, sizeof (line), "%s:\n", level);
	fputs (line, out);

	// The level's own sky settings, when the Global tab is in level scope: the
	// entries that differ from the globals, so the rest of the level keeps
	// following the config.
	if (!qre.sky_global)
		RT_SkySettings_WriteLevel (out);

	// The fog block is always part of the section: the Global tab authors the
	// level's fog, so the session has to carry it even when only a light
	// changed. (The color getter fills four floats, hence the local.)
	fog.has_fog = true;
	Fog_GetColor (color);
	fog.color[0] = color[0];
	fog.color[1] = color[1];
	fog.color[2] = color[2];
	fog.density = Fog_GetDensity ();

	fputs ("  fog:\n", out);
	q_snprintf (line, sizeof (line), "    color: %02x%02x%02x\n",
	            (int)(CLAMP (0.0f, fog.color[0], 1.0f) * 255.0f + 0.5f) & 0xff,
	            (int)(CLAMP (0.0f, fog.color[1], 1.0f) * 255.0f + 0.5f) & 0xff,
	            (int)(CLAMP (0.0f, fog.color[2], 1.0f) * 255.0f + 0.5f) & 0xff);
	fputs (line, out);
	q_snprintf (line, sizeof (line), "    density: %.6g\n", fog.density);
	fputs (line, out);
	q_snprintf (line, sizeof (line), "    enabled: %s\n", Fog_Enabled () ? "true" : "false");
	fputs (line, out);

	if (count > 0)
	{
		fputs ("  lights:\n", out);
		for (i = 0; i < count; i++)
			RT_CustomLights_WriteEntry (out, &lights[i]);
	}

	QRE_CustomWriteLocalVolumes (out);
}

// Whether the lines indented under a just-read key form an emitter list. The
// key name alone cannot tell the root list from a level named like it, so the
// body decides. The file position is the same after the call as before it.
static qboolean QRE_NextIsEmitterBody (FILE *f)
{
	char     probe[2048];
	qboolean emitter = false;
	long     pos = ftell (f);

	if (pos < 0)
		return false;

	while (fgets (probe, sizeof (probe), f))
	{
		char *p = probe;

		if (probe[0] == '#')
			continue;

		while (*p == ' ' || *p == '\t')
			p++;

		if (!strncmp (p, "- name:", 7))
		{
			emitter = true;
			break;
		}

		if (probe[0] != ' ' && probe[0] != '\t' && probe[0] != '\r' && probe[0] != '\n')
			break; // the next root line; the body was not an emitter list
	}

	fseek (f, pos, SEEK_SET);
	return emitter;
}

// Copies the level sections of a lights file into the session, leaving out the
// current level's section (when the Custom tab was touched) and, of a merged
// file, the emitter list under the root "qray_lights:" key.
static void QRE_WriteLevelBlocks (FILE *out, const char *source, const char *skip_level, int *last_char)
{
	FILE    *in = fopen (source, "r");
	char     line[2048];
	qboolean skipping = false;
	qboolean started = false;
	qboolean first_line = true;

	if (!in)
		return;

	while (fgets (line, sizeof (line), in))
	{
		char *start = first_line ? QRE_SkipUtf8Bom (line) : line;

		first_line = false;

		if (!started)
		{
			if (start[0] == '#' || start[0] == ' ' || start[0] == '\t' ||
			    start[0] == '\r' || start[0] == '\n')
				continue;
			started = true;
		}

		if (skipping)
		{
			if (start[0] == ' ' || start[0] == '\t' || start[0] == '\r' || start[0] == '\n')
				continue;
			skipping = false;
		}

		if (start[0] == '-' && !strncmp (start, "- name:", 7))
		{
			skipping = true;
			continue;
		}

		if (start[0] != ' ' && start[0] != '\t' && start[0] != '#' &&
		    start[0] != '\r' && start[0] != '\n')
		{
			char *colon = strchr (start, ':');

			if (colon)
			{
				char  key[64];
				char *e = colon;
				int   n;

				while (e > start && (e[-1] == ' ' || e[-1] == '\t'))
					e--;
				n = (int)(e - start);
				if (n >= (int)sizeof (key))
					n = (int)sizeof (key) - 1;
				memcpy (key, start, (size_t)n);
				key[n] = '\0';
				q_strlwr (key);

				if (!strcmp (key, "qray_lights"))
				{
					skipping = true;
					continue;
				}
				if (!strcmp (key, "lights") && QRE_NextIsEmitterBody (in))
				{
					skipping = true;
					continue;
				}
				if (skip_level && !strcmp (key, skip_level))
				{
					skipping = true;
					continue;
				}
			}
		}

		QRE_FputsTrack (start, out, last_char);
	}

	fclose (in);
}

#define QRE_LIGHTS_ROOT_NONE   0
#define QRE_LIGHTS_ROOT_LEGACY 1 // the old root key, "lights:"
#define QRE_LIGHTS_ROOT_QRAY   2 // the namespaced root key, "qray_lights:"

// Which root emitter key the target carries, if any. "qray_lights:" is the
// namespaced root; a bare "lights:" is the root only when its body is an
// emitter list, so a section named "lights" belongs to that level.
static int QRE_FileLightsRootKind (const char *path)
{
	FILE    *f = fopen (path, "r");
	char     line[2048];
	int      kind = QRE_LIGHTS_ROOT_NONE;
	qboolean first_line = true;

	if (!f)
		return QRE_LIGHTS_ROOT_NONE;

	while (fgets (line, sizeof (line), f))
	{
		char *start = first_line ? QRE_SkipUtf8Bom (line) : line;

		first_line = false;
		if (!strncmp (start, "qray_lights:", 12))
		{
			kind = QRE_LIGHTS_ROOT_QRAY;
			break;
		}
		if (kind == QRE_LIGHTS_ROOT_NONE && !strncmp (start, "lights:", 7) &&
		    QRE_NextIsEmitterBody (f))
			kind = QRE_LIGHTS_ROOT_LEGACY;
	}

	fclose (f);
	return kind;
}

static int QRE_LightTouchedIndex (const char *name)
{
	int i;

	for (i = 0; i < qre.light_touched_count && i < QRE_TOUCHED_MAX; i++)
	{
		if (!q_strcasecmp (qre.light_touched[i], name))
			return i;
	}
	return -1;
}

static void QRE_LightWriteClearingEntry (FILE *out, const char *name)
{
	fprintf (out, "  - name: %s\n", name);
	fprintf (out, "    group_edit: true\n");
}

// Writes one touched emitter entry when it still resolves (or emits a clearing
// entry when clearing/removing an override inherited from a lower-precedence
// lights file); false when the writer has nothing to say about it.
static qboolean QRE_LightWriteTouched (FILE *out, qboolean *written, int index)
{
	const char *name;
	rt_light_t *l;

	if (index < 0 || index >= qre.light_touched_count || written[index])
		return false;

	name = qre.light_touched[index];
	l = RT_LIGHT_Find (name);
	if (l && RT_LIGHT_HasFields (l))
	{
		RT_LIGHT_WriteEntry (out, l);
		written[index] = true;
		return true;
	}

	if (RT_LIGHT_HasInheritedOverride (name))
	{
		QRE_LightWriteClearingEntry (out, name);
		written[index] = true;
		return true;
	}

	return false;
}

// True when the entry is a touched one that was removed (e.g. a #uniqueID
// override dropped on rejoining its group) or no longer carries any authored
// field: the block in the target is stale and has to leave with the save.
static qboolean QRE_LightDropTouched (qboolean *written, int index)
{
	rt_light_t *l;

	if (index < 0 || index >= qre.light_touched_count || written[index])
		return false;

	l = RT_LIGHT_Find (qre.light_touched[index]);
	if (l && RT_LIGHT_HasFields (l))
		return false;

	written[index] = true;
	return true;
}

static int QRE_LightWriteMissing (FILE *out, qboolean *written)
{
	int i, count = 0;

	for (i = 0; i < qre.light_touched_count && i < QRE_TOUCHED_MAX; i++)
	{
		if (QRE_LightWriteTouched (out, written, i))
			count++;
	}

	return count;
}

// Writes qray.lights.editor.yaml: one file with the emitter overrides under the
// root "qray_lights:" key and one section per level for the custom lights and the
// fog. A merged target keeps its own text: only the touched emitter blocks and
// the current level's section are replaced, so comments and keys the loader
// does not understand survive a save.
static int QRE_WriteLightSession (void)
{
	char        names[QRE_SESSION_NAMES_MAX][RT_LIGHT_NAME_MAX];
	int         name_count = 0;
	int         orig_name_count = 0;
	char        level[64];
	char        legacy_emitter[MAX_OSPATH];
	char        legacy_custom[MAX_OSPATH];
	const char *emitter_source;
	qboolean    custom_touched = QRE_CustomTouched () || qre.force_write;
	qboolean    target_exists = QRE_FileExists (qre.target_file) ? true : false;
	int         root_kind = target_exists ? QRE_FileLightsRootKind (qre.target_file) : QRE_LIGHTS_ROOT_NONE;
	qboolean    merged_target = (root_kind != QRE_LIGHTS_ROOT_NONE);
	FILE       *out;
	qboolean    wrote = false;
	int         last_char = '\n';
	int         i, n;

	if (qre.light_touched_count <= 0 && !custom_touched)
		return QRE_WRITE_EMPTY;

	if (!QRE_CreateDir (com_gamedir))
	{
		QRE_Notify ("cannot create %s", com_gamedir);
		return QRE_WRITE_ERROR;
	}

	q_snprintf (legacy_emitter, sizeof (legacy_emitter), "%s/lights.yaml", com_gamedir);
	q_snprintf (legacy_custom, sizeof (legacy_custom), "%s/qray/lights.yaml", com_gamedir);

	emitter_source = target_exists ? qre.target_file : legacy_emitter;

	if (QRE_FileExists (emitter_source))
	{
		name_count = RT_LIGHT_ReadNames (emitter_source, names, QRE_SESSION_NAMES_MAX);
		orig_name_count = name_count;
	}

	for (i = 0; i < qre.light_touched_count && name_count < QRE_SESSION_NAMES_MAX; i++)
	{
		for (n = 0; n < name_count; n++)
		{
			if (!q_strcasecmp (names[n], qre.light_touched[i]))
				break;
		}
		if (n == name_count)
			q_strlcpy (names[name_count++], qre.light_touched[i], RT_LIGHT_NAME_MAX);
	}

	RT_CustomLights_LevelKey (cl.worldmodel ? cl.worldmodel->name : "", level, sizeof (level));

	out = fopen (qre.editor_file, "w");
	if (!out)
	{
		QRE_Notify ("cannot write %s", qre.editor_file);
		return QRE_WRITE_ERROR;
	}

	if (!merged_target)
	{
		// no merged target yet: write the canonical file and copy the level
		// sections the old files carry
		const char *level_source = target_exists ? qre.target_file : legacy_custom;

		fprintf (out, "%s", RT_LIGHT_Header ());
		fprintf (out, "qray_lights:\n");
		last_char = '\n';
		for (i = 0; i < name_count; i++)
		{
			rt_light_t *l = RT_LIGHT_Find (names[i]);

			if (l && RT_LIGHT_HasFields (l))
			{
				RT_LIGHT_WriteEntry (out, l);
				last_char = '\n';
				wrote = true;
			}
			else if (QRE_LightTouchedIndex (names[i]) >= 0)
			{
				if (RT_LIGHT_HasInheritedOverride (names[i]))
				{
					QRE_LightWriteClearingEntry (out, names[i]);
					last_char = '\n';
					wrote = true;
				}
				else if (i < orig_name_count)
				{
					wrote = true;
				}
			}
		}

		if (QRE_FileExists (level_source))
			QRE_WriteLevelBlocks (out, level_source, custom_touched ? level : NULL, &last_char);

		if (custom_touched)
		{
			if (last_char != '\n')
			{
				fputc ('\n', out);
				last_char = '\n';
			}
			QRE_CustomWriteLevel (out, level);
			last_char = '\n';
			wrote = true;
		}
	}
	else
	{
		FILE    *in = fopen (qre.target_file, "r");
		char     line[2048];
		qboolean written[QRE_TOUCHED_MAX];
		qboolean skipping = false;
		qboolean in_lights = false;
		qboolean lights_closed = false;
		qboolean level_written = false;
		qboolean first_line = true;

		if (!in)
		{
			fclose (out);
			remove (qre.editor_file);
			return QRE_WRITE_ERROR;
		}

		memset (written, 0, sizeof (written));

		while (fgets (line, sizeof (line), in))
		{
			char *start = first_line ? QRE_SkipUtf8Bom (line) : line;
			char *p = start;

			first_line = false;

			if (skipping)
			{
				char *q = start;

				while (*q == ' ' || *q == '\t')
					q++;

				if (in_lights && (!strncmp (q, "- name:", 7) || !strncmp (q, "name:", 5)))
				{
					skipping = false; // the next block already starts
				}
				else if (start[0] == ' ' || start[0] == '\t' || start[0] == '\r' || start[0] == '\n')
				{
					continue; // the body of the block that was replaced
				}
				else
				{
					skipping = false;
				}
			}

			while (*p == ' ' || *p == '\t')
				p++;

			if (in_lights && (!strncmp (p, "- name:", 7) || !strncmp (p, "name:", 5)))
			{
				char name[RT_LIGHT_NAME_MAX];
				int  touched;

				QRE_ParseYamlNameValue (strchr (p, ':') + 1, name, sizeof (name));

				touched = QRE_LightTouchedIndex (name);
				if (touched >= 0)
				{
					if (written[touched] ||
					    QRE_LightWriteTouched (out, written, touched) ||
					    QRE_LightDropTouched (written, touched))
					{
						last_char = '\n';
						wrote = true;
						skipping = true;
						continue;
					}
				}
			}

			if (start[0] != ' ' && start[0] != '\t' && start[0] != '\r' && start[0] != '\n')
			{
				char *colon = strchr (start, ':');

				if (start[0] != '#' && colon)
				{
					char  key[64];
					char *e = colon;
					int   len;

					while (e > start && (e[-1] == ' ' || e[-1] == '\t'))
						e--;
					len = (int)(e - start);
					if (len >= (int)sizeof (key))
						len = (int)sizeof (key) - 1;
					memcpy (key, start, (size_t)len);
					key[len] = '\0';
					q_strlwr (key);

					if (!strcmp (key, "qray_lights"))
					{
						in_lights = true;
						QRE_FputsTrack (line, out, &last_char);
						continue;
					}
					if (!strcmp (key, "lights") && QRE_NextIsEmitterBody (in))
					{
						in_lights = true;
						QRE_FputsTrack ("qray_lights:\n", out, &last_char); // migrate the old root key
						continue;
					}

					if (in_lights && !lights_closed)
					{
						in_lights = false;
						lights_closed = true;
						if (last_char != '\n')
						{
							fputc ('\n', out);
							last_char = '\n';
						}
						if (QRE_LightWriteMissing (out, written) > 0)
						{
							last_char = '\n';
							wrote = true;
						}
					}

					if (custom_touched && !level_written && !strcmp (key, level))
					{
						if (last_char != '\n')
						{
							fputc ('\n', out);
							last_char = '\n';
						}
						QRE_CustomWriteLevel (out, level);
						last_char = '\n';
						level_written = true;
						wrote = true;
						skipping = true;
						continue;
					}
				}
			}

			QRE_FputsTrack (line, out, &last_char);
		}

		if (!lights_closed)
		{
			if (last_char != '\n')
			{
				fputc ('\n', out);
				last_char = '\n';
			}
			if (QRE_LightWriteMissing (out, written) > 0)
			{
				last_char = '\n';
				wrote = true;
			}
		}

		if (custom_touched && !level_written)
		{
			if (last_char != '\n')
			{
				fputc ('\n', out);
				last_char = '\n';
			}
			fprintf (out, "\n");
			QRE_CustomWriteLevel (out, level);
			last_char = '\n';
			wrote = true;
		}

		if (in)
			fclose (in);
	}

	if (!wrote)
	{
		fclose (out);
		remove (qre.editor_file);
		return QRE_WRITE_EMPTY;
	}

	if (ferror (out) || fflush (out) != 0)
	{
		QRE_Notify ("write error in %s", qre.editor_file);
		fclose (out);
		remove (qre.editor_file);
		return QRE_WRITE_ERROR;
	}
	fclose (out);

	Con_Printf ("qr editor: session written to %s\n", qre.editor_file);
	return QRE_WRITE_WROTE;
}

static int QRE_WriteSession (void)
{
	// A drag whose mouse-up never arrived (the panel swallowed it when it
	// opened over the light) is not a committed edit: the write must see the
	// pre-drag values, not the frozen draft it left on the light.
	QRE_CancelLightDrag ();
	QRE_CustomGizmoCancel ();

	if (qre.mode == QRE_MODE_LIGHT)
		return QRE_WriteLightSession ();
	return QRE_WriteMergedSession (qre.touched, qre.touched_count);
}

static void QRE_RestoreModeState (qboolean to_disk)
{
	if (qre.mode == QRE_MODE_LIGHT)
	{
		QRE_RestoreLightSnapshot (to_disk);
		if (to_disk)
		{
			RT_SkySettings_EndSession ();
			qre.sky_global = RT_SkySettings_LevelHasBlock () ? false : true;
		}
	}
	else
	{
		QRE_RestoreSnapshot (to_disk);
		QRE_ReapplyTouched ();
		QRE_WaterRestore (to_disk);
	}

	if (to_disk && qre.applied_wrote_config)
	{
		Host_WriteConfiguration ();
		qre.applied_wrote_config = false;
	}
}

static void QRE_ClearSessionState (void)
{
	qre.touched_count = 0;
	qre.applied_touched_count = 0;
	qre.light_touched_count = 0;
	qre.applied_light_touched_count = 0;
	qre.force_write = false;
	qre.has_applied = false;
	qre.applied_wrote_config = false;
	qre.dirty_count = 0;
	memset (qre.dirty_full, 0, sizeof (qre.dirty_full));
	memset (qre.dirty_light, 0, sizeof (qre.dirty_light));
}

static void QRE_DtalDebugOff (void)
{
	if (CVAR_TO_INT32 (rt_dtal_debug) != 0)
		QR_Editor_HostCvarSet ("rt_dtal_debug", "0");
}

static void QRE_ResetBlockSelections (void)
{
	for (int i = 0; i < QRE_GROUP_MAX; i++)
	{
		qre.luma_sel[i] = -1;
		qre_instances[0].luma_sel[i] = -1;
		qre_instances[1].luma_sel[i] = -1;
		qre.sss_sel[i] = -1;
		qre_instances[0].sss_sel[i] = -1;
		qre_instances[1].sss_sel[i] = -1;
	}
}

static void QRE_BackToChooser (void)
{
	if (Tasks_IsWorker ())
	{
		qre_actions.back_to_chooser = true;
		return;
	}

	QRE_CursorMode (true);
	QRE_TextureErrorClear ();
	qre.texture_browser_open = false;

	qre.choosing = true;
	qre.exit_prompt = false;
	qre.reset_prompt = false;
	qre.reset_pending = false;
	qre.regen_prompt = false;
	qre.regen_pending = false;
	qre.prompt_from_flying = false;
	qre.panel_open = true;

	QRE_FrameOverrideRelease (true);

	qre.pick_model = NULL;
	qre.pick_surf = NULL;
	qre.pick_ent = NULL;
	qre.pick_glt = NULL;
	qre.hover_model = NULL;
	qre.hover_surf = NULL;
	qre.hover_ent = NULL;
	qre.hover_glt = NULL;
	qre.pick_name[0] = '\0';
	qre.hover_light = -1;
	qre.group_count = 0;
	qre.extra_count = 0;
	qre.tmp_appended = false;
	qre.mat_clip_valid = false;
	qre.luma_clip_valid = false;
	qre.sss_clip_valid = false;
	memset (qre_instances, 0, sizeof (qre_instances));
	QRE_ResetBlockSelections ();
	qre_instance_cur = 0;
	qre.sel_light_valid = false;
	qre.custom_placing = false;
	qre.custom_cloning = false;
	QRE_CustomGizmoCancel ();
	qre.custom_dragging = false;
	QRE_CancelLightDrag ();
	QRE_ClearSunPlacement ();
	QRE_DtalDebugOff ();
	RT_SkySettings_EndSession ();
	qre.mat_tab = 0;
	qre.light_tab = 0;
	qre.entity_preview_model = NULL;
	qre.entity_sel_model = NULL;

	QRE_FreePreview ();
	QR_GUI_ClearInputState ();

	qre.target_file[0] = '\0';
	qre.editor_file[0] = '\0';
	qre.backup_file[0] = '\0';

	QRE_ClearSessionState ();
}

static void QRE_ResetCvar (const char *name)
{
	cvar_t *var = name ? Cvar_FindVar (name) : NULL;

	if (var && var->default_string && !(var->flags & CVAR_ROM))
		QR_Editor_HostCvarSet (var->name, var->default_string);
}

static qboolean QRE_ResetRemoveFile (const char *path)
{
	if (!path[0] || remove (path) == 0 || errno == ENOENT)
		return true;

	QRE_Notify ("cannot remove %s; reset failed", path);
	return false;
}

static void QRE_ResetRemoveOptional (const char *path)
{
	if (path && path[0])
		remove (path);
}

#ifdef _WIN32
static void QRE_ResetRemoveLegacyMaterials (const char *gamedir)
{
	char            pattern[MAX_OSPATH];
	WIN32_FIND_DATAA fd;
	HANDLE           h;

	q_snprintf (pattern, sizeof (pattern), "%s/materials/*.yaml", gamedir);
	h = FindFirstFileA (pattern, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;

	do
	{
		char path[MAX_OSPATH];

		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;

		q_snprintf (path, sizeof (path), "%s/materials/%s", gamedir, fd.cFileName);
		remove (path);
	} while (FindNextFileA (h, &fd));

	FindClose (h);
}
#else
static void QRE_ResetRemoveLegacyMaterials (const char *gamedir)
{
	char           dirpath[MAX_OSPATH];
	DIR           *dir;
	struct dirent *entry;

	if ((size_t)q_snprintf (dirpath, sizeof (dirpath), "%s/materials", gamedir) >= sizeof (dirpath))
		return;

	dir = opendir (dirpath);
	if (!dir)
		return;

	while ((entry = readdir (dir)) != NULL)
	{
		char        path[MAX_OSPATH];
		const char *dot;

		if (!strcmp (entry->d_name, ".") || !strcmp (entry->d_name, ".."))
			continue;
		dot = strrchr (entry->d_name, '.');
		if (!dot || q_strcasecmp (dot, ".yaml") != 0)
			continue;
		if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", dirpath, entry->d_name) >= sizeof (path))
			continue;
		if (Sys_FileType (path) == FS_ENT_DIRECTORY)
			continue;

		remove (path);
	}

	closedir (dir);
}
#endif

// Marks the level's light models as light materials and writes the entries to
// qray.materials.yaml (created when missing). Only the models in
// rt_level_light_models are touched; the map's own light entities are not.
static void QRE_RegenerateLights (void)
{
	char regen_touched[QRE_TOUCHED_MAX][MAX_QPATH];
	int  regen_count = 0;
	char target[MAX_OSPATH], editor[MAX_OSPATH], backup[MAX_OSPATH];
	char saved_target[MAX_OSPATH], saved_editor[MAX_OSPATH], saved_backup[MAX_OSPATH];
	const char *list = Cvar_VariableString ("rt_level_light_models");
	const char *p = list;
	int  saved_mode = qre.mode;
	int  count = 0;

	while (p && *p)
	{
		char           token[MAX_QPATH];
		char           name[MAX_QPATH];
		char          *tok;
		int            length = 0;
		int            k;
		rt_material_t *mat;
		rt_material_t  created;

		while (*p == ' ' || *p == '\t')
			p++;

		while (*p && *p != ' ' && *p != '\t' && length < (int)sizeof (token) - 1)
			token[length++] = *p++;

		token[length] = '\0';

		for (k = 0; token[k]; k++)
		{
			if (token[k] == '\\')
				token[k] = '/';
		}
		tok = token;
		if (tok[0] == '.' && tok[1] == '/')
			tok += 2;
		while (*tok == '/')
			tok++;
		q_strlwr (tok);

		if (!tok[0])
			continue;

		if (strchr (tok, '/'))
			q_snprintf (name, sizeof (name), "%s:frame0", tok);
		else
			q_snprintf (name, sizeof (name), "progs/%s:frame0", tok);
		q_strlwr (name);

		mat = RT_MAT_Find (name);

		if (!mat)
		{
			QRE_InitDefault (&created, name);
			created.is_light = true;
			RT_MAT_AppendGlobal (&created);
			mat = RT_MAT_Find (name);
		}

		if (!mat)
			continue;

		mat->is_light = true;

		if (mat->light_brightness <= 0.0f)
			mat->light_brightness = 1.0f;

		if (!mat->has_light_color && !mat->filename_emissive[0])
		{
			mat->has_light_color = true;
			RT_GetGlobalLightColor (mat->light_color);
		}

		if (!QRE_NameInList (regen_touched, regen_count, name))
		{
			if (regen_count < QRE_TOUCHED_MAX)
				q_strlcpy (regen_touched[regen_count++], name, MAX_QPATH);
			TexMgr_ReloadImagesForTextureName (name);
			count++;
		}
	}

	if (count == 0)
	{
		QRE_Notify ("rt_level_light_models is empty");
		return;
	}

	RT_InvalidateSurfacePackCache ();
	Atomic_StoreUInt32 (&rt_require_static_submit, true);
	Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);

	q_strlcpy (saved_target, qre.target_file, sizeof (saved_target));
	q_strlcpy (saved_editor, qre.editor_file, sizeof (saved_editor));
	q_strlcpy (saved_backup, qre.backup_file, sizeof (saved_backup));

	q_snprintf (target, sizeof (target), "%s/qray.materials.yaml", com_gamedir);
	q_snprintf (editor, sizeof (editor), "%s/qray.materials.editor.yaml", com_gamedir);
	q_snprintf (backup, sizeof (backup), "%s/qray.backup_materials.yaml", com_gamedir);

	qre.mode = QRE_MODE_MATERIAL;
	q_strlcpy (qre.target_file, target, sizeof (qre.target_file));
	q_strlcpy (qre.editor_file, editor, sizeof (qre.editor_file));
	q_strlcpy (qre.backup_file, backup, sizeof (qre.backup_file));

	if (QRE_WriteMergedSession (regen_touched, regen_count) != QRE_WRITE_WROTE ||
	    (QRE_FileExists (target) && !QRE_CopyFile (target, backup)) ||
	    !QRE_CopyFile (editor, target))
	{
		qre.mode = saved_mode;
		q_strlcpy (qre.target_file, saved_target, sizeof (qre.target_file));
		q_strlcpy (qre.editor_file, saved_editor, sizeof (qre.editor_file));
		q_strlcpy (qre.backup_file, saved_backup, sizeof (qre.backup_file));
		QRE_Notify ("cannot write qray.materials.yaml");
		return;
	}

	remove (editor);

	qre.mode = saved_mode;
	q_strlcpy (qre.target_file, saved_target, sizeof (qre.target_file));
	q_strlcpy (qre.editor_file, saved_editor, sizeof (qre.editor_file));
	q_strlcpy (qre.backup_file, saved_backup, sizeof (qre.backup_file));

	QRE_Notify ("marked %d level light model%s in qray.materials.yaml",
	            count, count == 1 ? "" : "s");
}

static void QRE_ResetAll (void)
{
	const int mode = qre.mode;
	char      legacy[MAX_OSPATH];
	int       i;

	if (!QRE_ResetRemoveFile (qre.editor_file) ||
	    !QRE_ResetRemoveFile (qre.target_file))
		return;

	if (mode == QRE_MODE_LIGHT)
	{

		q_snprintf (legacy, sizeof (legacy), "%s/lights.yaml", com_gamedir);
		if (!QRE_ResetRemoveFile (legacy))
			return;
		q_snprintf (legacy, sizeof (legacy), "%s/qray/lights.yaml", com_gamedir);
		if (!QRE_ResetRemoveFile (legacy))
			return;

		q_snprintf (legacy, sizeof (legacy), "%s/lights.editor.yaml", com_gamedir);
		QRE_ResetRemoveOptional (legacy);
		q_snprintf (legacy, sizeof (legacy), "%s/backup_lights.yaml", com_gamedir);
		QRE_ResetRemoveOptional (legacy);
		q_snprintf (legacy, sizeof (legacy), "%s/qray/lights.editor.yaml", com_gamedir);
		QRE_ResetRemoveOptional (legacy);
		q_snprintf (legacy, sizeof (legacy), "%s/qray/backup_lights.yaml", com_gamedir);
		QRE_ResetRemoveOptional (legacy);
	}
	else
	{
		q_snprintf (legacy, sizeof (legacy), "%s/materials.yaml", com_gamedir);
		if (!QRE_ResetRemoveFile (legacy))
			return;

		q_snprintf (legacy, sizeof (legacy), "%s/materials.editor.yaml", com_gamedir);
		QRE_ResetRemoveOptional (legacy);
		q_snprintf (legacy, sizeof (legacy), "%s/backup_materials.yaml", com_gamedir);
		QRE_ResetRemoveOptional (legacy);
		QRE_ResetRemoveLegacyMaterials (com_gamedir);
	}

	QRE_BackToChooser ();

	if (mode == QRE_MODE_LIGHT)
	{
		for (i = 0; i < (int)countof (qre_globals); i++)
			QRE_ResetCvar (QRE_GlobalCvarName (&qre_globals[i]));
		QRE_ResetCvar ("rt_sky_sun_edit");
		RT_LIGHT_Reload ();

		// the files are gone and the cvars are back at their defaults: those
		// defaults are the globals from here on
		RT_SkySettings_AdoptGlobals ();
		RT_CustomLights_ChangeMap (cl.mapname);
		Fog_NewMap ();
		RT_CustomLights_ApplyFog ();
		if (cl.worldmodel != NULL)
			RT_UploadWorldLights ();
	}
	else
	{
		for (i = 0; i < (int)countof (qre_water); i++)
			QRE_ResetCvar (qre_water[i].name);
		for (i = 0; i < (int)countof (qre_mat_cvars); i++)
			QRE_ResetCvar (qre_mat_cvars[i]);
		QRE_ResetCvar ("rt_water_color");
		QRE_ResetCvar ("rt_water_acidcolor");
		RT_MAT_Reload ();
		TexMgr_ReloadAllImages ();
	}

	RT_InvalidateSurfacePackCache ();
	Atomic_StoreUInt32 (&rt_require_static_submit, true);
	Host_WriteConfiguration ();
	QRE_StartMode (mode);
	QRE_Notify ("all saved %s work and settings reset to defaults", mode == QRE_MODE_LIGHT ? "light" : "material");
}

// "Save" of the exit dialog: the target is backed up first, then the session
// file becomes the target (a mod's qray.materials.yaml / qray.lights.yaml, so
// they override id1's).
static void QRE_SessionSave (void)
{
	const qboolean light = (qre.mode == QRE_MODE_LIGHT) ? true : false;
	qboolean       globals;
	qboolean       entries;
	qboolean       had_target;

	if (Tasks_IsWorker ())
	{
		qre_actions.session_save = true;
		return;
	}

	// the live cvars belong to the scope they were edited in, so the session
	// sees the edit and the writer knows what the level's own set now is
	if (light)
		RT_SkySettings_CaptureScope ();

	globals = light
	          ? (QRE_GlobalsTouched () || QRE_SkyGlobalTouched () || qre.applied_wrote_config)
	          : (QRE_WaterTouched () || qre.applied_wrote_config);
	entries = light
	          ? (qre.light_touched_count > 0 || QRE_CustomTouched () || qre.force_write)
	          : (qre.touched_count > 0);
	had_target = QRE_FileExists (qre.target_file);

	if (entries)
	{
		const int write_res = QRE_WriteSession ();

		if (write_res == QRE_WRITE_ERROR)
		{
			QRE_Notify ("the session could not be written");
			return;
		}
	}

	if (globals)
		Host_WriteConfiguration ();

	if (!QRE_FileExists (qre.editor_file))
	{
		if (light)
			RT_SkySettings_CommitSession (qre.sky_global);
		QRE_BackToChooser ();
		QRE_Notify (globals ? "settings written to the config" : "nothing to save");
		return;
	}

	if (had_target && !QRE_CopyFile (qre.target_file, qre.backup_file))
	{
		QRE_Notify ("cannot write %s; the session is kept", qre.backup_file);
		return;
	}
	if (!QRE_CopyFile (qre.editor_file, qre.target_file))
	{
		QRE_Notify ("cannot write %s; the session is kept", qre.target_file);
		return;
	}

	remove (qre.editor_file);

	// what the save carried is the state from here on: in global scope the
	// level's own set is gone with the file's block
	if (light)
		RT_SkySettings_CommitSession (qre.sky_global);

	QRE_BackToChooser ();

	if (light)
		QRE_Notify (had_target ? "qray.lights.yaml saved; qray.backup_lights.yaml holds the previous file"
		                       : "qray.lights.yaml saved");
	else
		QRE_Notify (had_target ? "qray.materials.yaml saved; qray.backup_materials.yaml holds the previous file"
		                       : "qray.materials.yaml saved");

	if (globals)
		QRE_Notify ("settings written to the config");
}

// "Discard": the session files go away and the original values come back on
// screen; nothing on disk is touched.
static void QRE_SessionDiscard (void)
{
	if (Tasks_IsWorker ())
	{
		qre_actions.session_discard = true;
		return;
	}

	QRE_RestoreModeState (true);
	remove (qre.editor_file);
	QRE_BackToChooser ();
	QRE_Notify ("changes discarded");
}

// Exit (button, Esc, the console command): ask about the session when there is
// one, go back to the chooser when nothing was changed (while choosing, Esc and
// the chooser's Exit close the editor).
static void QRE_RequestExit (void)
{
	qboolean touched;

	if (Tasks_IsWorker ())
	{
		qre_actions.request_exit = true;
		return;
	}

	if (qre.choosing)
	{
		QRE_StopEditor (false);
		return;
	}

	if (qre.mode == QRE_MODE_LIGHT)
		RT_SkySettings_CaptureScope ();

	touched = (qre.mode == QRE_MODE_LIGHT)
	          ? (QRE_LightSessionTouched () || qre.force_write)
	          : (qre.touched_count > 0 || QRE_WaterTouched ());

	if (!touched && !qre.has_applied && !qre.applied_wrote_config && !QRE_FileExists (qre.editor_file))
	{
		QRE_BackToChooser ();
		return;
	}

	if (!qre.panel_open)
	{
		qre.prompt_from_flying = true;
		QRE_CursorMode (true);
	}
	qre.exit_prompt = true;
}

static qboolean QRE_TextureBrowserImage (const char *name)
{
	const char *dot = strrchr (name, '.');

	if (!dot)
		return false;

	return !q_strcasecmp (dot, ".tga") || !q_strcasecmp (dot, ".png") ||
	       !q_strcasecmp (dot, ".jpg") || !q_strcasecmp (dot, ".jpeg");
}

static void QRE_TextureBrowserDirname (const char *path, char *out, size_t outsize)
{
	char *slash;

	q_strlcpy (out, path ? path : "", outsize);
	slash = strrchr (out, '/');
	if (slash)
		*slash = '\0';
	else
		out[0] = '\0';
}

// Only standalone image files (.tga/.png/.jpg/.jpeg) can be reloaded reliably
// by RT_MAT_LoadTexture after a restart; skip embedded .bsp/.mdl/.lmp archives.
static qboolean QRE_TextureBrowserWantedFile (const char *name)
{
	if (!name || !name[0])
		return false;
	return QRE_TextureBrowserImage (name);
}

static int QRE_TextureBrowserAddOrigin (qre_textbrowser_catalog_t *catalog, const char *path, int is_pak)
{
	int i;

	if (!catalog || !path || !path[0])
		return -1;

	for (i = 0; i < catalog->origin_count; i++)
	{
		if (catalog->origin_is_pak[i] == (unsigned char)(is_pak ? 1 : 0) &&
		    !strcmp (catalog->origin_paths[i], path))
			return i;
	}

	if (catalog->origin_count >= QRE_TEXTBROWSER_ORIGIN_MAX)
		return -1;

	i = catalog->origin_count++;
	q_strlcpy (catalog->origin_paths[i], path, sizeof (catalog->origin_paths[i]));
	catalog->origin_is_pak[i] = (unsigned char)(is_pak ? 1 : 0);
	return i;
}

static void QRE_TextureBrowserAddEntry (qre_textbrowser_catalog_t *catalog,
                                       const char *source, const char *name, const char *tree,
                                       int kind, const char *asset, int offset, int width, int height,
                                       int origin, int filepos)
{
	char   path[MAX_QPATH];
	size_t i;

	if (!catalog || !name || !name[0] || catalog->raw_count >= QRE_TEXTBROWSER_MAX)
		return;

	q_strlcpy (path, name, sizeof (path));
	for (i = 0; path[i]; i++)
	{
		if (path[i] == '\\')
			path[i] = '/';
	}

	while (path[0] == '.' && path[1] == '/')
		memmove (path, path + 2, strlen (path + 2) + 1);
	while (path[0] == '/')
		memmove (path, path + 1, strlen (path + 1) + 1);

	if (!path[0])
		return;

	i = (size_t)catalog->raw_count++;
	q_strlcpy (catalog->names[i], path, MAX_QPATH);
	q_strlcpy (catalog->sources[i], source ? source : "", sizeof (catalog->sources[0]));
	q_strlcpy (catalog->assets[i], asset ? asset : "", sizeof (catalog->assets[0]));
	q_strlcpy (catalog->trees[i], tree ? tree : "", sizeof (catalog->trees[0]));
	catalog->kinds[i] = (unsigned char)kind;
	catalog->offsets[i] = offset;
	catalog->widths[i] = width;
	catalog->heights[i] = height;
	catalog->origins[i] = (unsigned short)(origin >= 0 ? origin : 0xffff);
	catalog->filepos[i] = filepos;
}

static void QRE_TextureBrowserAddImage (qre_textbrowser_catalog_t *catalog, const char *source,
                                        const char *name, int origin, int filepos)
{
	char path[MAX_QPATH];
	char tree[MAX_QPATH];
	char *dot;

	q_strlcpy (path, name, sizeof (path));
	dot = strrchr (path, '.');
	if (dot && QRE_TextureBrowserImage (path))
		*dot = '\0';
	QRE_TextureBrowserDirname (path, tree, sizeof (tree));
	QRE_TextureBrowserAddEntry (catalog, source, path, tree, QRE_TB_FILE, name, 0, 0, 0, origin, filepos);
}

static void QRE_TextureBrowserScanDir (qre_textbrowser_catalog_t *catalog, const char *source,
                                       const char *root, const char *relative, int depth, int origin,
                                       const atomic_uint32_t *cancel)
{
#ifdef _WIN32
	WIN32_FIND_DATAA find;
	HANDLE           handle;
	char             pattern[MAX_OSPATH];
	char             child[MAX_QPATH];

	if (depth > 8)
		return;

	if ((size_t)q_snprintf (pattern, sizeof (pattern), "%s/%s/*", root, relative) >= sizeof (pattern))
		return;

	handle = FindFirstFileA (pattern, &find);
	if (handle == INVALID_HANDLE_VALUE)
		return;

	do
	{
		if (cancel && Atomic_LoadUInt32 ((atomic_uint32_t *) cancel))
			break;
		if (!strcmp (find.cFileName, ".") || !strcmp (find.cFileName, ".."))
			continue;

		if ((size_t)q_snprintf (child, sizeof (child), "%s/%s", relative, find.cFileName) >= sizeof (child))
			continue;

		if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			QRE_TextureBrowserScanDir (catalog, source, root, child, depth + 1, origin, cancel);
		else if (QRE_TextureBrowserImage (child))
			QRE_TextureBrowserAddImage (catalog, source, child, origin, 0);
	} while (FindNextFileA (handle, &find));

	FindClose (handle);
#else
	DIR *dir;
	struct dirent *entry;
	char pattern[MAX_OSPATH];

	if (depth > 8)
		return;

	if ((size_t)q_snprintf (pattern, sizeof (pattern), "%s/%s", root, relative) >= sizeof (pattern))
		return;

	dir = opendir (pattern);
	if (!dir)
		return;

	while ((entry = readdir (dir)) != NULL)
	{
		char child[MAX_QPATH];
		char path[MAX_OSPATH];

		if (cancel && Atomic_LoadUInt32 ((atomic_uint32_t *) cancel))
			break;
		if (!strcmp (entry->d_name, ".") || !strcmp (entry->d_name, ".."))
			continue;

		if ((size_t)q_snprintf (child, sizeof (child), "%s/%s", relative, entry->d_name) >= sizeof (child))
			continue;
		if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", root, child) >= sizeof (path))
			continue;

		if (Sys_FileType (path) == FS_ENT_DIRECTORY)
			QRE_TextureBrowserScanDir (catalog, source, root, child, depth + 1, origin, cancel);
		else if (QRE_TextureBrowserImage (child))
			QRE_TextureBrowserAddImage (catalog, source, child, origin, 0);
	}

	closedir (dir);
#endif
}

static void QRE_TextureBrowserSourceFromPath (const char *path, char *out, size_t outsize)
{
	char   tmp[MAX_OSPATH];
	char  *base;
	char  *slash;
	size_t len;

	q_strlcpy (tmp, path ? path : "", sizeof (tmp));

	for (len = 0; tmp[len]; len++)
	{
		if (tmp[len] == '\\')
			tmp[len] = '/';
	}
	while (len > 0 && tmp[len - 1] == '/')
		tmp[--len] = '\0';

	base = strrchr (tmp, '/');
	base = base ? base + 1 : tmp;

	{
		const char *dot = strrchr (base, '.');

		if (dot && (!q_strcasecmp (dot, ".pak") || !q_strcasecmp (dot, ".pkz")))
		{
			slash = strrchr (tmp, '/');
			if (slash)
			{
				*slash = '\0';
				base = strrchr (tmp, '/');
				base = base ? base + 1 : tmp;
			}
		}
	}

	q_strlcpy (out, base, outsize);
}

typedef struct
{
	qre_textbrowser_build_job_t *job;
	const char                  *source;
} qre_textbrowser_pkz_context_t;

static int QRE_TextureBrowserCollectPkzFile (const char *name, void *context)
{
	qre_textbrowser_pkz_context_t *ctx = (qre_textbrowser_pkz_context_t *) context;

	if (!ctx || !ctx->job || !name || !name[0])
		return 0;

	if (ctx->job->numpkz >= ctx->job->maxpkz)
	{
		int   max = ctx->job->maxpkz ? ctx->job->maxpkz * 2 : 1024;
		void *files;

		if (max > QRE_TEXTBROWSER_MAX)
			max = QRE_TEXTBROWSER_MAX;
		if (max <= ctx->job->maxpkz)
			return 0;

		files = Mem_Realloc (ctx->job->pkz, (size_t)max * sizeof (ctx->job->pkz[0]));
		if (!files)
			return 0;
		ctx->job->pkz = (qre_textbrowser_pkzfile_t *) files;
		ctx->job->maxpkz = max;
	}

	q_strlcpy (ctx->job->pkz[ctx->job->numpkz].name, name, MAX_QPATH);
	q_strlcpy (ctx->job->pkz[ctx->job->numpkz].source, ctx->source ? ctx->source : "",
	           sizeof (ctx->job->pkz[ctx->job->numpkz].source));
	ctx->job->numpkz++;
	return 0;
}

static qre_textbrowser_build_job_t *QRE_TextureBrowserCreateBuildJob (void)
{
	static const char *const pkz_exts[] = { ".tga", ".png", ".jpg", ".jpeg" };
	static const char *const pkz_dirs[] = { "textures/", "progs/" };
	qre_textbrowser_build_job_t *job;
	searchpath_t                *search;
	char                         source[32];

	job = (qre_textbrowser_build_job_t *)Mem_Alloc (sizeof (*job));
	if (!job)
		return NULL;

	job->catalog = qre_textbrowser_building;
	job->loaded = (char (*)[MAX_QPATH])Mem_Alloc ((size_t)QRE_TEXTBROWSER_MAX * MAX_QPATH);
	if (job->loaded)
		job->numloaded = TexMgr_CollectTextureNames (job->loaded, QRE_TEXTBROWSER_MAX);

	for (search = com_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			qre_textbrowser_pak_t *pak;
			int                   i, count = 0;

			if (job->numpaks >= QRE_TEXTBROWSER_ORIGIN_MAX)
				break;

			for (i = 0; i < search->pack->numfiles; i++)
			{
				if (QRE_TextureBrowserWantedFile (search->pack->files[i].name))
					count++;
			}
			if (!count)
				continue;

			pak = &job->paks[job->numpaks++];
			q_strlcpy (pak->filename, search->pack->filename, sizeof (pak->filename));
			QRE_TextureBrowserSourceFromPath (search->pack->filename, source, sizeof (source));
			q_strlcpy (pak->source, source, sizeof (pak->source));
			pak->files = (qre_textbrowser_pakfile_t *)Mem_Alloc ((size_t)count * sizeof (pak->files[0]));
			if (!pak->files)
				continue;

			for (i = 0; i < search->pack->numfiles; i++)
			{
				const packfile_t *file = &search->pack->files[i];

				if (!QRE_TextureBrowserWantedFile (file->name))
					continue;
				q_strlcpy (pak->files[pak->numfiles].name, file->name, MAX_QPATH);
				pak->files[pak->numfiles].filepos = file->filepos;
				pak->files[pak->numfiles].filelen = file->filelen;
				pak->numfiles++;
			}
		}
		else if (search->rt_pkz)
		{
			qre_textbrowser_pkz_context_t ctx;
			int                            d, e;

			QRE_TextureBrowserSourceFromPath (search->filename, source, sizeof (source));
			ctx.job = job;
			ctx.source = source;
			for (d = 0; d < (int)countof (pkz_dirs); d++)
			{
				for (e = 0; e < (int)countof (pkz_exts); e++)
					RT_PKZ_ListArchiveFiles (search->rt_pkz, pkz_dirs[d], pkz_exts[e], QRE_TextureBrowserCollectPkzFile, &ctx);
			}
		}
		else
		{
			qre_textbrowser_dir_t *dir;

			if (job->numdirs >= QRE_TEXTBROWSER_ORIGIN_MAX)
				break;

			dir = &job->dirs[job->numdirs++];
			q_strlcpy (dir->filename, search->filename, sizeof (dir->filename));
			QRE_TextureBrowserSourceFromPath (search->filename, source, sizeof (source));
			q_strlcpy (dir->source, source, sizeof (dir->source));
		}
	}

	return job;
}

static void QRE_TextureBrowserFreeBuildJob (qre_textbrowser_build_job_t *job)
{
	int i;

	if (!job)
		return;

	for (i = 0; i < job->numpaks; i++)
	{
		if (job->paks[i].files)
			Mem_Free (job->paks[i].files);
	}
	if (job->pkz)
		Mem_Free (job->pkz);
	if (job->loaded)
		Mem_Free (job->loaded);
	Mem_Free (job);
}

static int QRE_TextureBrowserCompare (const void *a, const void *b)
{
	const int *ia = (const int *) a;
	const int *ib = (const int *) b;
	const qre_textbrowser_catalog_t *catalog = qre_textbrowser_sort_catalog
	                                           ? qre_textbrowser_sort_catalog : qre_textbrowser_active;
	const char *sa = catalog->sources[*ia];
	const char *sb = catalog->sources[*ib];
	const char *na = catalog->names[*ia];
	const char *nb = catalog->names[*ib];
	int         cmp = q_strcasecmp (sa, sb);

	if (!cmp)
		cmp = q_strcasecmp (na, nb);
	if (!cmp)
		cmp = strcmp (na, nb);

	return cmp;
}

static int QRE_TextureBrowserCompareNameOnly (const void *a, const void *b)
{
	const int *ia = (const int *) a;
	const int *ib = (const int *) b;
	const qre_textbrowser_catalog_t *catalog = qre_textbrowser_sort_catalog
	                                           ? qre_textbrowser_sort_catalog : qre_textbrowser_active;

	return q_strcasecmp (catalog->names[*ia], catalog->names[*ib]);
}

static qboolean QRE_TextureBrowserHasSortedFile (const qre_textbrowser_catalog_t *catalog,
                                                 int file_count, const char *name)
{
	int lo = 0;
	int hi = file_count - 1;

	while (lo <= hi)
	{
		const int mid = lo + (hi - lo) / 2;
		const int cmp = q_strcasecmp (catalog->names[catalog->order[mid]], name);

		if (cmp == 0)
			return true;
		if (cmp < 0)
			lo = mid + 1;
		else
			hi = mid - 1;
	}

	return false;
}

static void QRE_TextureBrowserAddLoaded (qre_textbrowser_catalog_t *catalog,
                                         const char *name)
{
	char tree[MAX_QPATH];

	QRE_TextureBrowserDirname (name, tree, sizeof (tree));
	QRE_TextureBrowserAddEntry (catalog, "loaded", name, tree, QRE_TB_LOADED, "", 0, 0, 0, -1, 0);
}

static void QRE_TextureBrowserAddPak (qre_textbrowser_catalog_t *catalog,
                                      const qre_textbrowser_pak_t *pak,
                                      const atomic_uint32_t *cancel)
{
	int origin, i;

	origin = QRE_TextureBrowserAddOrigin (catalog, pak->filename, 1);
	for (i = 0; i < pak->numfiles; i++)
	{
		const qre_textbrowser_pakfile_t *entry = &pak->files[i];

		if (Atomic_LoadUInt32 ((atomic_uint32_t *) cancel))
			break;

		if (QRE_TextureBrowserImage (entry->name))
			QRE_TextureBrowserAddImage (catalog, pak->source, entry->name, origin, entry->filepos);
	}
}

static void QRE_TextureBrowserAddDir (qre_textbrowser_catalog_t *catalog,
                                      const qre_textbrowser_dir_t *dir,
                                      const atomic_uint32_t *cancel)
{
	static const char *const loose_dirs[] = { "textures", "progs", "gfx", "vault", "maps" };
	char                     path[MAX_OSPATH];
	int                      d, origin;

	origin = QRE_TextureBrowserAddOrigin (catalog, dir->filename, 0);
	for (d = 0; d < (int)countof (loose_dirs); d++)
	{
		if (cancel && Atomic_LoadUInt32 ((atomic_uint32_t *) cancel))
			return;
		if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", dir->filename, loose_dirs[d]) < sizeof (path) &&
		    Sys_FileType (path) == FS_ENT_DIRECTORY)
			QRE_TextureBrowserScanDir (catalog, dir->source, dir->filename, loose_dirs[d], 0, origin, cancel);
	}
}

static void QRE_TextureBrowserBuildWorker (void *payload)
{
	qre_textbrowser_build_job_t *job = *(qre_textbrowser_build_job_t **)payload;
	qre_textbrowser_catalog_t   *catalog;
	int                          i, file_count, unique, previous;

	if (!job || !job->catalog)
		return;

	catalog = job->catalog;
	catalog->raw_count = 0;
	catalog->origin_count = 0;

	for (i = 0; i < job->numpaks; i++)
	{
		if (Atomic_LoadUInt32 (&job->cancel))
			goto done;
		QRE_TextureBrowserAddPak (catalog, &job->paks[i], &job->cancel);
	}

	for (i = 0; i < job->numdirs; i++)
	{
		if (Atomic_LoadUInt32 (&job->cancel))
			goto done;
		QRE_TextureBrowserAddDir (catalog, &job->dirs[i], &job->cancel);
	}

	for (i = 0; i < job->numpkz; i++)
	{
		if (Atomic_LoadUInt32 (&job->cancel))
			goto done;
		QRE_TextureBrowserAddImage (catalog, job->pkz[i].source, job->pkz[i].name, -1, 0);
	}

	if (Atomic_LoadUInt32 (&job->cancel))
		goto done;

	// Only expose "loaded" entries that are backed by an image file on disk/PAK/PKZ
	// so every texture picked from the browser reloads cleanly after restart.
	file_count = catalog->raw_count;
	if (file_count > 0 && job->numloaded > 0)
	{
		for (i = 0; i < file_count; i++)
			catalog->order[i] = i;

		qre_textbrowser_sort_catalog = catalog;
		if (file_count > 1)
			qsort (catalog->order, (size_t)file_count, sizeof (catalog->order[0]),
			       QRE_TextureBrowserCompareNameOnly);
		qre_textbrowser_sort_catalog = NULL;

		for (i = 0; i < job->numloaded; i++)
		{
			if (Atomic_LoadUInt32 (&job->cancel))
				goto done;
			if (QRE_TextureBrowserHasSortedFile (catalog, file_count, job->loaded[i]))
				QRE_TextureBrowserAddLoaded (catalog, job->loaded[i]);
		}
	}

	if (Atomic_LoadUInt32 (&job->cancel))
		goto done;

	for (i = 0; i < catalog->raw_count; i++)
		catalog->order[i] = i;

	qre_textbrowser_sort_catalog = catalog;
	if (catalog->raw_count > 1)
		qsort (catalog->order, catalog->raw_count, sizeof (catalog->order[0]), QRE_TextureBrowserCompare);
	qre_textbrowser_sort_catalog = NULL;

	unique = 0;
	previous = -1;
	for (i = 0; i < catalog->raw_count; i++)
	{
		const int index = catalog->order[i];

		if (previous < 0 ||
		    q_strcasecmp (catalog->sources[index], catalog->sources[previous]) ||
		    q_strcasecmp (catalog->names[index], catalog->names[previous]))
		{
			catalog->items[unique] = catalog->names[index];
			catalog->item_sources[unique] = catalog->sources[index];
			catalog->item_trees[unique] = catalog->trees[index];
			catalog->entry_index[unique] = index;
			unique++;
			previous = index;
		}
	}

	catalog->count = unique;

done:
	Atomic_StoreUInt32 (&job->done, 1);
}

static void QRE_TextureBrowserStartBuild (void)
{
	qre_textbrowser_build_job_t *job;

	if (qre_textbrowser_built)
		return;

	if (qre_textbrowser_build_task != INVALID_TASK_HANDLE)
	{
		qre_textbrowser_build_wanted = true;
		qre_textbrowser_loading = true;
		return;
	}

	qre_textbrowser_building = (qre_textbrowser_active == &qre_textbrowser_catalogs[0])
	                           ? &qre_textbrowser_catalogs[1] : &qre_textbrowser_catalogs[0];
	qre_textbrowser_preview_epoch++;
	job = QRE_TextureBrowserCreateBuildJob ();
	if (!job)
	{
		qre_textbrowser_loading = false;
		return;
	}

	job->generation = (int)++qre_textbrowser_build_generation;
	qre_textbrowser_build_job = job;
	qre_textbrowser_loading = true;
	qre_textbrowser_build_task = Task_AllocateAssignFuncAndSubmit (QRE_TextureBrowserBuildWorker, &job, sizeof (job));
	Con_Printf ("qr editor: texture catalog scanning in the background\n");
}

static void QRE_TextureBrowserPumpBuild (void)
{
	qre_textbrowser_build_job_t *job;
	qboolean                     commit;

	if (qre_textbrowser_build_task == INVALID_TASK_HANDLE)
		return;
	if (!qre_textbrowser_build_job ||
	    !Atomic_LoadUInt32 (&qre_textbrowser_build_job->done))
		return;

	Task_Join (qre_textbrowser_build_task, SDL_MUTEX_MAXWAIT);
	qre_textbrowser_build_task = INVALID_TASK_HANDLE;
	job = qre_textbrowser_build_job;
	qre_textbrowser_build_job = NULL;
	commit = job && qre.active && job->generation == (int)qre_textbrowser_build_generation &&
	         !Atomic_LoadUInt32 (&job->cancel);

	if (commit)
	{
		qre_textbrowser_catalog_t *done = job->catalog;

		done->revision = qre_textbrowser_active->revision + 1;
		qre_textbrowser_active = done;
		qre_textbrowser_building = (done == &qre_textbrowser_catalogs[0])
		                           ? &qre_textbrowser_catalogs[1] : &qre_textbrowser_catalogs[0];
		qre_textbrowser_built = true;
		QRE_TexturePreviewClear ();
		Con_Printf ("qr editor: texture catalog ready: %d entries\n", qre_textbrowser_active->count);
	}

	QRE_TextureBrowserFreeBuildJob (job);
	qre_textbrowser_loading = false;

	if (qre_textbrowser_build_wanted && !qre_textbrowser_built && qre.active)
	{
		qre_textbrowser_build_wanted = false;
		QRE_TextureBrowserStartBuild ();
	}
}

static void QRE_TextureBrowserShutdownTasks (void)
{
	if (qre_textbrowser_build_job)
		Atomic_StoreUInt32 (&qre_textbrowser_build_job->cancel, 1);
	if (qre_textbrowser_build_task != INVALID_TASK_HANDLE)
	{
		Task_Join (qre_textbrowser_build_task, SDL_MUTEX_MAXWAIT);
		qre_textbrowser_build_task = INVALID_TASK_HANDLE;
	}
	if (qre_textbrowser_build_job)
	{
		QRE_TextureBrowserFreeBuildJob (qre_textbrowser_build_job);
		qre_textbrowser_build_job = NULL;
	}
	qre_textbrowser_build_wanted = false;
	qre_textbrowser_loading = false;

	if (qre_textbrowser_preview_job)
		Atomic_StoreUInt32 (&qre_textbrowser_preview_job->cancel, 1);
	if (qre_textbrowser_preview_task != INVALID_TASK_HANDLE)
	{
		Task_Join (qre_textbrowser_preview_task, SDL_MUTEX_MAXWAIT);
		qre_textbrowser_preview_task = INVALID_TASK_HANDLE;
	}
	if (qre_textbrowser_preview_job)
	{
		int i;

		for (i = 0; i < qre_textbrowser_preview_job->count; i++)
		{
			if (qre_textbrowser_preview_job->results[i].thumb)
			{
				Mem_Free (qre_textbrowser_preview_job->results[i].thumb);
				qre_textbrowser_preview_job->results[i].thumb = NULL;
			}
		}
		Mem_Free (qre_textbrowser_preview_job);
		qre_textbrowser_preview_job = NULL;
	}
	qre_textbrowser_preview_queue_count = 0;
}

static void QRE_OpenTextureBrowser (int g, int p)
{
	char active[MAX_OSPATH];

	if (g < 0 || g >= qre.group_count)
		return;

	QRE_TexturePreviewClear ();
	TexMgr_SetExternalTextureResolver (QRE_TextureBrowserResolve);
	QRE_ActiveModDir (active, sizeof (active));

	qre.texture_browser_open = true;
	qre.texture_browser_group = g;
	qre.texture_browser_param = p;

	QR_GUI_TextureBrowserReset (QRE_GetText (qre.group[g], p));
	if (!qre_textbrowser_built)
	{
		QRE_TextureBrowserStartBuild ();
		Con_Printf ("qr editor: texture browser: scanning, active mod %s\n", active);
	}
	else
	{
		Con_Printf ("qr editor: texture browser: %d entries, active mod %s\n",
		            qre_textbrowser_active->count, active);
	}
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

static void QRE_StopEditor (qboolean restore)
{
	if (Tasks_IsWorker ())
	{
		// the panel asked for the stop: the drain runs it on the main thread
		// (SDL, the input grabs and the pause state are host state)
		qre_actions.stop = true;
		qre_actions.stop_restore = restore;
		return;
	}

	if (!qre.active)
		return;

	if (qre.panel_drawing)
	{
		qre.stop_pending = true;
		qre.stop_pending_restore = restore;
		return;
	}

	// revert whatever was not saved, then restore the player's view
	QRE_CancelLightDrag ();
	QRE_CustomGizmoCancel ();
	qre.panel_open = true;
	QRE_ClearSunPlacement ();
	QRE_DtalDebugOff ();
	if (!qre.choosing)
	{
		if (restore)
		{
			QRE_RestoreModeState (true);
		}
		else
		{
			// The level went away or is being replaced: do not reload map
			// textures or touch map-scoped lists, but still roll back global
			// tables, cvars and config.cfg to the disk baseline.
			if (qre.mode == QRE_MODE_LIGHT)
			{
				if (qre.snap_disk_lights)
				{
					memcpy (RT_LIGHT_List (NULL), qre.snap_disk_lights,
					        (size_t)qre.snap_disk_light_count * sizeof (rt_light_t));
					RT_LIGHT_SetCount (qre.snap_disk_light_count);
				}
				QRE_GlobalsRestore (true);
			}
			else
			{
				if (qre.snap_disk_global)
				{
					int map_count = 0;

					RT_MAT_GetList (RT_MAT_LIST_MAP, &map_count);
					memcpy (RT_MAT_GetList (RT_MAT_LIST_GLOBAL, NULL), qre.snap_disk_global,
					        (size_t)qre.snap_disk_global_count * sizeof (rt_material_t));
					RT_MAT_SetListCounts (qre.snap_disk_global_count, map_count);
				}
				QRE_WaterRestore (true);
			}
			RT_SkySettings_EndSession ();
			if (qre.applied_wrote_config)
			{
				Host_WriteConfiguration ();
				qre.applied_wrote_config = false;
			}
		}
	}

	// with the editor gone the sky settings are the level's and the config's
	// again, not a session's, and the frame the panel drove belongs to the
	// entity again (skip entity writeback when !restore, e.g. map change)
	RT_SkySettings_EndSession ();
	QRE_FrameOverrideRelease (restore);

	if (qre.entity_preview_model != NULL && cl.viewent.model == qre.entity_preview_model)
		cl.viewent.model = NULL;

	qre.active = false;
	qre.mode = QRE_MODE_MATERIAL;
	qre.choosing = false;
	qre.panel_open = false;
	qre.texture_browser_open = false;
	qre.torch = false;
	qre.entity_preview_model = NULL;
	qre.entity_sel_model = NULL;
	qre.entity_list_built = false;
	qre.exit_prompt = false;
	qre.prompt_from_flying = false;
	qre.reset_prompt = false;
	qre.reset_pending = false;
	qre.regen_prompt = false;
	qre.regen_pending = false;
	qre.custom_placing = false;
	qre.custom_cloning = false;
	qre.pick_model = NULL;
	qre.pick_surf = NULL;
	qre.pick_ent = NULL;
	qre.pick_glt = NULL;
	qre.hover_model = NULL;
	qre.hover_surf = NULL;
	qre.hover_ent = NULL;
	qre.hover_glt = NULL;

	QRE_TextureBrowserShutdownTasks ();
	QRE_FreePreview ();
	QRE_TexturePreviewClear ();

	// the world runs again: only lift the pause the editor itself set, so a
	// pause toggled meanwhile is left as the player left it; a session the
	// editor did not save goes away with it
	if (sv.paused)
		sv.paused = qre.sv_paused_prev;
	if (qre.editor_file[0])
		remove (qre.editor_file);
	qre.target_file[0] = '\0';
	qre.editor_file[0] = '\0';
	qre.backup_file[0] = '\0';
	QRE_ClearSessionState ();
	QRE_ResetActions ();

	VectorCopy (qre.player_viewangles, cl.viewangles);

	QRE_FreeSnapshot ();
	QRE_FreeLightSnapshot ();

	QR_GUI_ClearInputState ();
	if (key_dest == key_game)
		IN_Activate ();
	SDL_ShowCursor (SDL_ENABLE);
	QR_GUI_SetMouseCursor (0);
	Cursor_SetStandard (0);

	QRE_Notify ("editor closed");
}

static void QRE_StartMode (int mode)
{
	const char *name = (mode == QRE_MODE_LIGHT) ? "light" : "material";

	if (Tasks_IsWorker ())
	{
		qre_actions.start_mode = mode;
		return;
	}

	if (mode == QRE_MODE_LIGHT)
		QRE_DtalDebugOff ();

	qre.choosing = false;
	qre.mode = mode;
	QRE_ClearSessionState ();

	if (mode == QRE_MODE_LIGHT)
	{
		QRE_TakeLightSnapshot (true);
		QRE_TakeGlobalsSnapshot (true);

		// the sky settings the level carries are the session's starting point:
		// a level with its own block opens in level scope and one without
		// opens global, and that state is what the session's snapshot keeps
		qre.sky_global = RT_SkySettings_LevelHasBlock () ? false : true;
		RT_SkySettings_SetScope (!qre.sky_global);
		RT_SkySettings_BeginSession ();

		// the light session: the gamedir's qray.lights.yaml holds both the
		// emitter overrides and the custom lights and fog, with the session file
		// carrying the edits until the exit dialog decides and the backup keeping
		// the target as it was before a save
		q_snprintf (qre.target_file, sizeof (qre.target_file), "%s/qray.lights.yaml", com_gamedir);
		q_snprintf (qre.editor_file, sizeof (qre.editor_file), "%s/qray.lights.editor.yaml", com_gamedir);
		q_snprintf (qre.backup_file, sizeof (qre.backup_file), "%s/qray.backup_lights.yaml", com_gamedir);
	}
	else
	{
		QRE_TakeSnapshot (true);
		QRE_TakeWaterSnapshot (true);

		// the session files: the target is the gamedir's own qray.materials.yaml
		// (for a mod that is the mod's file, which the loader reads after id1's
		// and lets override it), the session file carries the edits until the
		// exit dialog decides, and the backup keeps the target as it was before
		// a save
		q_snprintf (qre.target_file, sizeof (qre.target_file), "%s/qray.materials.yaml", com_gamedir);
		q_snprintf (qre.editor_file, sizeof (qre.editor_file), "%s/qray.materials.editor.yaml", com_gamedir);
		q_snprintf (qre.backup_file, sizeof (qre.backup_file), "%s/qray.backup_materials.yaml", com_gamedir);
	}

	// a session file left by a crash or a map change belongs to a session that
	// is over: it must not be saved by this one
	remove (qre.editor_file);

	Con_Printf ("qr %s editor: on (fly: WASD + mouse; LMB selects a face; ESC returns to the menu)\n", name);
}

static void QRE_StartEditor (void)
{
	if (qre.active)
	{
		Con_Printf ("qr editor: already running\n");
		return;
	}
	if (cls.state != ca_connected || !cl.worldmodel || cls.signon != SIGNONS || cl.intermission)
	{
		Con_Printf ("qr editor: a playable level must be loaded first\n");
		return;
	}
	if (!sv.active || svs.maxclients > 1 || cls.demoplayback)
	{
		Con_Printf ("qr editor: single player only (the world has to be frozen)\n");
		return;
	}
	if (CVAR_TO_FLOAT (rt_truelight) != 1.0f)
	{
		Con_Printf ("qr editor: rt_truelight must be 1 (the new light system)\n");
		return;
	}

	PhotoCam_Stop ();
	Observer_Stop ();
	if (SNDEQ_DialogActive ())
		SNDEQ_CloseDialog ();

	memset (&qre, 0, sizeof (qre));
	memset (qre_instances, 0, sizeof (qre_instances));
	QRE_ResetBlockSelections ();
	QRE_ResetActions ();
	QRE_TextureBrowserShutdownTasks ();
	qre_textbrowser_built = false;
	qre_instance_cur = 0;
	qre.active = true;
	qre.panel_open = false;
	qre.mode = QRE_MODE_MATERIAL;
	qre.choosing = true;

	VectorCopy (r_refdef.vieworg, qre.cam_origin);
	VectorCopy (cl.viewangles, qre.player_viewangles);

	// freeze the world: the server stops thinking and moving, cl.time stops
	// advancing (CL_ReadFromServer) and the frame time handed to the renderer is
	// the held clock, so poses, textures, particles, the water warp and the
	// clouds all stand still. cl.paused is deliberately not touched: the engine
	// skips V_CalcRefdef -- and with it the editor camera -- while it is set.
	qre.sv_paused_prev = sv.paused;
	qre.pause_world = true;
	sv.paused = true;

	QRE_CursorMode (true);
	Cursor_SetStandard (1);

	Con_Printf ("qr editor: choose the mode (Material Editor / Light Editor)\n");
}

static void QR_Editor_Start_f (void)
{
	QRE_StartEditor ();
}

static void QR_Editor_Stop_f (void)
{
	if (qre.active)
		QRE_RequestExit ();
}

// Verbose reload diagnostics of the live material editor: logs every texture a
// reload reads (with its file offset) and dumps the synthesized albedo/RME/normal
// of the first reload of a material to <gamedir>/qre_dump.
cvar_t qr_material_editor_debug = { "qr_material_editor_debug", "0", CVAR_NONE };

/* The developer master switch: it gates the editor commands and the visibility
   of the historical `developer` cvar, which exists only while it is on. */
cvar_t qr_devmode = { "qr_devmode", "0", CVAR_NONE };

static qboolean qre_devmode_on;

static cmd_function_t *qre_devmode_editor_cmd;
static cmd_function_t *qre_devmode_stop_cmd;
static cmd_function_t *qre_devmode_regen_cmd;

static void QRE_RegenerateLights_f (void)
{
	if (!qre.active || qre.choosing || qre.mode != QRE_MODE_LIGHT || !qre.target_file[0])
	{
		Con_Printf ("qr_lights_regen: open the Light Editor first\n");
		return;
	}

	QRE_RegenerateLights ();
}

static void QRE_DevmodeCommands (qboolean on)
{
	if (on)
	{
		if (qre_devmode_editor_cmd == NULL)
			qre_devmode_editor_cmd = Cmd_AddCommand2 ("qr_editor", QR_Editor_Start_f, src_command);
		if (qre_devmode_stop_cmd == NULL)
			qre_devmode_stop_cmd = Cmd_AddCommand2 ("qr_editor_stop", QR_Editor_Stop_f, src_command);
		if (qre_devmode_regen_cmd == NULL)
			qre_devmode_regen_cmd = Cmd_AddCommand2 ("qr_lights_regen", QRE_RegenerateLights_f, src_command);

		if (!(developer.flags & CVAR_REGISTERED))
			Cvar_RegisterVariable (&developer);

		Observer_Register ();

		Con_Printf ("devmode: on (qr_editor, qr_editor_stop, camera_observer and the developer cvar are available)\n");
	}
	else
	{
		if (qre_devmode_editor_cmd != NULL)
		{
			Cmd_RemoveCommand (qre_devmode_editor_cmd);
			qre_devmode_editor_cmd = NULL;
		}
		if (qre_devmode_stop_cmd != NULL)
		{
			Cmd_RemoveCommand (qre_devmode_stop_cmd);
			qre_devmode_stop_cmd = NULL;
		}
		if (qre_devmode_regen_cmd != NULL)
		{
			Cmd_RemoveCommand (qre_devmode_regen_cmd);
			qre_devmode_regen_cmd = NULL;
		}

		Observer_Unregister ();
		Cvar_UnregisterVariable (&developer);

		Con_Printf ("devmode: off (the dev commands are gone)\n");
	}
}

static void QRE_DevmodeChanged_f (cvar_t *var)
{
	if (var != &qr_devmode)
		return;

	if (CVAR_TO_BOOL (qr_devmode) == qre_devmode_on)
		return;

	qre_devmode_on = CVAR_TO_BOOL (qr_devmode);

	if (qre_devmode_on)
	{
		QRE_DevmodeCommands (true);
		return;
	}

	if (qre.active)
	{
		Con_Printf ("qr editor: closed, qr_devmode is off\n");
		QRE_StopEditor ((cls.state == ca_connected && cl.worldmodel != NULL) ? true : false);
	}

	QRE_DevmodeCommands (false);
}

void QR_Editor_Init (void)
{
	static qboolean qr_editor_registered = false;
	int             font_handle = -1;
	int             font_size = 0;
	void           *font_data = NULL;

	if (qr_editor_registered)
		return;
	qr_editor_registered = true;

	Cvar_RegisterVariable (&qr_material_editor_debug);
	Cvar_RegisterVariable (&qr_devmode);
	Cvar_SetCallback (&qr_devmode, QRE_DevmodeChanged_f);

	// the font is part of the game data, next to the cursor artwork
	font_size = COM_OpenFile ("gfx/Roboto-Regular.ttf", &font_handle, NULL);
	if (font_handle != -1 && font_size > 0)
	{
		font_data = malloc ((size_t)font_size);
		if (font_data)
			Sys_FileRead (font_handle, font_data, font_size);
		COM_CloseFile (font_handle);
	}

	QR_GUI_Init (VID_GetWindow (), vulkan_globals.instance, font_data, font_size);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

qboolean QR_Editor_Active (void)
{
	return qre.active;
}

qboolean QR_Editor_Frozen (void)
{
	return qre.active && qre.pause_world;
}

qboolean QR_Editor_PanelOpen (void)
{
	return qre.active && qre.panel_open;
}

qboolean QR_Editor_Flying (void)
{
	return qre.active && !qre.panel_open;
}

qboolean QR_Editor_ShowViewModel (void)
{
	return qre.active && qre.mode == QRE_MODE_MATERIAL && qre.mat_tab == 1 &&
	       qre.entity_preview_model != NULL && !cl.intermission;
}

void QR_Editor_SunPlacement (qboolean on)
{
	if (!qre.active)
		return;
	if (on && (qre.choosing || qre.mode != QRE_MODE_LIGHT ||
	           qre.reset_prompt || qre.regen_prompt || qre.exit_prompt))
		return;

	QRE_CursorMode (!on);
}

qboolean QR_Editor_TorchOn (void)
{
	return qre.active && qre.torch;
}

void QR_Editor_TorchOrigin (vec3_t out)
{
	vec3_t fwd, right, up;

	AngleVectors (cl.viewangles, fwd, right, up);
	VectorCopy (qre.cam_origin, out);
	VectorMA (out, 24.0f, fwd, out);
	VectorMA (out, 8.0f, up, out);
}

void QR_Editor_Pick (void)
{
	if (!QR_Editor_Flying ())
		return;
	QRE_DoPick (true);
}

// The Custom tab's placement mode: while it is on, the fire button drops the new
// light where the crosshair hits (the last hover pick's hit point, just in front
// of the surface); with nothing under the crosshair it goes a step ahead of the
// camera. Either way the editor comes back to the cursor mode with the new light
// selected.
static int QRE_CustomLightIndexForUnique (uint64_t uniqueID)
{
	if (uniqueID <= (uint64_t)UINT32_MAX)
		return -1;
	return (int)(uniqueID - (uint64_t)UINT32_MAX - 1);
}

static void QRE_UpdateLightDrag (void)
{
	vec3_t target;

	if (!qre.light_dragging)
		return;

	// the light follows the surface under the crosshair, or hangs 128 units
	// ahead of the camera when the ray hits nothing
	if (QRE_TraceImpact ())
		VectorMA (qre.pick_impact, -8.0f, vpn, target);
	else
		VectorMA (qre.cam_origin, 128.0f, vpn, target);

	if (qre.light_drag_custom >= 0)
	{
		int                count = 0;
		rt_custom_light_t *custom = RT_CustomLights (&count);

		if (custom && qre.light_drag_custom < count)
			VectorCopy (target, custom[qre.light_drag_custom].origin);
	}
	else if (qre.light_drag_entry)
	{
		VectorSubtract (target, qre.light_drag_emitter, qre.light_drag_entry->offset);
		qre.light_drag_entry->has_offset = true;
	}
}

static void QRE_CancelLightDrag (void)
{
	if (!qre.light_dragging)
		return;

	if (qre.light_drag_custom >= 0)
	{
		int                count = 0;
		rt_custom_light_t *custom = RT_CustomLights (&count);

		if (custom && qre.light_drag_custom < count)
			VectorCopy (qre.light_drag_custom_origin, custom[qre.light_drag_custom].origin);
	}
	else if (qre.light_drag_entry)
	{
		if (qre.light_drag_created)
			RT_LIGHT_Remove (qre.light_drag_key);
		else if (qre.light_drag_backup_valid)
			*qre.light_drag_entry = qre.light_drag_backup;
	}

	qre.light_dragging = false;
	qre.light_drag_entry = NULL;
}

qboolean QR_Editor_LightDragActive (void)
{
	return (qre.active && qre.light_dragging) ? true : false;
}

void QR_Editor_LightGrab (void)
{
	const rt_tracked_light_t *lights;
	int                       count = 0, index;

	if (!qre.active || qre.mode != QRE_MODE_LIGHT || !QR_Editor_Flying () || qre.light_dragging)
		return;

	index = QRE_LightUnderCrosshair ();
	if (index < 0)
		return;

	lights = RT_TRACK_Lights (&count);
	if (index >= count || !lights[index].ready)
		return;

	qre.light_drag_kind = lights[index].kind;
	q_strlcpy (qre.light_drag_name, lights[index].name, sizeof (qre.light_drag_name));
	qre.light_drag_custom = (lights[index].kind == RT_LIGHT_KIND_CUSTOM)
	                            ? QRE_CustomLightIndexForUnique (lights[index].uniqueID)
	                            : -1;
	qre.light_drag_entry = NULL;
	qre.light_drag_created = false;
	qre.light_drag_backup_valid = false;

	if (qre.light_drag_custom >= 0)
	{
		rt_custom_light_t *custom = RT_CustomLights (&count);

		if (!custom || qre.light_drag_custom >= count)
			return;

		VectorCopy (custom[qre.light_drag_custom].origin, qre.light_drag_custom_origin);
	}
	else
	{
		rt_light_t *inst;

		RT_LIGHT_MakeKey (lights[index].name, lights[index].uniqueID, qre.light_drag_key, sizeof (qre.light_drag_key));

		inst = RT_LIGHT_Find (qre.light_drag_key);
		if (inst)
		{
			qre.light_drag_backup = *inst;
			qre.light_drag_backup_valid = true;
		}
		else
		{
			rt_light_t *shared = RT_LIGHT_Ensure (lights[index].name);

			if (!shared)
				return;

			inst = RT_LIGHT_Ensure (qre.light_drag_key);
			if (!inst)
				return;

			*inst = *shared;
			q_strlcpy (inst->name, qre.light_drag_key, sizeof (inst->name));
			qre.light_drag_created = true;
		}

		inst->group_edit = false;
		qre.light_drag_entry = inst;

		if (inst->has_offset)
		{
			VectorSubtract (lights[index].position, inst->offset, qre.light_drag_emitter);
		}
		else
		{
			VectorCopy (lights[index].position, qre.light_drag_emitter);
		}
	}

	qre.light_dragging = true;
}

void QR_Editor_LightDrop (void)
{
	if (!qre.active || !qre.light_dragging)
		return;

	QRE_UpdateLightDrag ();

	if (qre.light_drag_custom < 0 && qre.light_drag_entry)
		QRE_TouchLight (qre.light_drag_key);

	qre.light_dragging = false;
	qre.light_drag_entry = NULL;
	QRE_Notify ("light moved");
}

static void QRE_CustomGizmoCancel (void)
{
	int                count = 0;
	rt_custom_light_t *lights;

	if (!qre.custom_dragging || qre.custom_drag_index < 0)
		return;

	lights = RT_CustomLights (&count);
	if (lights && qre.custom_drag_index < count)
	{
		// an arc drag moved the direction, not the origin
		if (qre.custom_drag_dir)
			VectorCopy (qre.custom_drag_dir_start, lights[qre.custom_drag_index].dir);
		else
			VectorCopy (qre.custom_drag_origin, lights[qre.custom_drag_index].origin);
	}

	qre.custom_dragging = false;
	qre.gizmo_fly_drag = false;
}

qboolean QR_Editor_GizmoDragActive (void)
{
	return (qre.active && qre.custom_dragging && qre.gizmo_fly_drag) ? true : false;
}

qboolean QR_Editor_GizmoPress (void)
{
	if (!qre.active || qre.mode != QRE_MODE_LIGHT || !QR_Editor_Flying () ||
	    qre.custom_dragging || qre.light_dragging || qre.custom_placing || qre.custom_cloning)
		return false;

	if (!QRE_CustomGizmoBegin ((float)glwidth * 0.5f, (float)glheight * 0.5f))
		return false;

	qre.gizmo_fly_drag = true;
	qre.gizmo_fly_mouse[0] = (float)glwidth * 0.5f;
	qre.gizmo_fly_mouse[1] = (float)glheight * 0.5f;
	qre.gizmo_fly_basis = false;

	{
		qre.gizmo_fly_anchor_local[0] = qre.gizmo_fly_anchor_local[1] = qre.gizmo_fly_anchor_local[2] = 0.0f;

		if (!qre.custom_drag_dir)
		{
			int                count = 0;
			rt_custom_light_t *custom = RT_CustomLights (&count);

			if (custom && qre.custom_drag_index >= 0 && qre.custom_drag_index < count)
			{
				vec3_t origin, w0, e, anchor;
				float  b, d, ee, denom, t;

				QRE_GizmoOrigin (&custom[qre.custom_drag_index], origin);
				VectorCopy (qre.custom_drag_vector, e);
				VectorSubtract (r_refdef.vieworg, origin, w0);
				b = DotProduct (vpn, e);
				d = DotProduct (vpn, w0);
				ee = DotProduct (e, w0);
				denom = 1.0f - b * b;
				t = (denom > 1e-4f) ? (ee - b * d) / denom : 0.0f;
				VectorMA (origin, t, e, anchor);
				VectorSubtract (anchor, origin, qre.gizmo_fly_anchor_local);

				// the drag keeps this screen basis: the camera turns with the
				// light, so a live re-projection would feed that rotation back
				// into the displacement
				qre.gizmo_fly_basis = QRE_GizmoAxisScreen (origin, qre.gizmo_fly_dir, &qre.gizmo_fly_len);
			}
		}
	}

	return true;
}

static void QRE_GizmoFlyFollow (void)
{
	int                count = 0;
	rt_custom_light_t *lights;
	rt_custom_light_t *l;
	vec3_t             origin, anchor, dir, angles;

	if (qre.custom_drag_dir || qre.custom_drag_index < 0)
		return;

	lights = RT_CustomLights (&count);
	if (qre.custom_drag_index >= count)
		return;

	l = &lights[qre.custom_drag_index];
	QRE_GizmoOrigin (l, origin);
	VectorAdd (origin, qre.gizmo_fly_anchor_local, anchor);
	VectorSubtract (anchor, r_refdef.vieworg, dir);

	if (VectorLength (dir) < 1.0f)
		return;

	VectorAngles (dir, NULL, angles);
	cl.viewangles[YAW] = angles[YAW];
	cl.viewangles[PITCH] = angles[PITCH];
}

void QR_Editor_GizmoMotion (int dx, int dy)
{
	if (!QR_Editor_GizmoDragActive ())
		return;

	qre.gizmo_fly_mouse[0] += (float)dx;
	qre.gizmo_fly_mouse[1] += (float)dy;
	QRE_CustomGizmoMove (qre.gizmo_fly_mouse[0], qre.gizmo_fly_mouse[1]);
	QRE_GizmoFlyFollow ();
}

void QR_Editor_GizmoRelease (void)
{
	if (!qre.custom_dragging && !qre.gizmo_fly_drag)
		return;

	qre.custom_dragging = false;
	qre.gizmo_fly_drag = false;
}

void QR_Editor_PlaceAtCrosshair (void)
{
	rt_custom_light_t *l;
	const qboolean     cloning = qre.custom_cloning;

	if (!qre.active || (!qre.custom_placing && !qre.custom_cloning))
		return;

	l = RT_CustomLights_Ensure ();
	if (!l)
	{
		QRE_Notify ("no room for another custom light");
		qre.custom_placing = false;
		qre.custom_cloning = false;
		return;
	}

	if (cloning)
		*l = qre.clone_source;

	if (QRE_TraceImpact ())
		VectorMA (qre.pick_impact, -8.0f, vpn, l->origin);
	else
		VectorMA (qre.cam_origin, 128.0f, vpn, l->origin);

	// the new light is the editor's selection: its row is open and the axis
	// arrows sit on it right away
	{
		int count = 0;

		(void)RT_CustomLights (&count);
		if (count > 0)
			qre.snap_custom_map[count - 1] = -1; // added this session: no original
		QRE_SelectCustomLight (count - 1);
	}

	qre.custom_placing = false;
	qre.custom_cloning = false;
	qre.light_tab = 1;
	QRE_CursorMode (true);
	QRE_Notify (cloning ? "light cloned; tune it in the Custom tab" : "light added; tune it in the Custom tab");
}

qboolean QR_Editor_PlacePending (void)
{
	return (qre.active && (qre.custom_placing || qre.custom_cloning)) ? true : false;
}

void QR_Editor_OnNewMap (void)
{
	if (qre.active)
	{
		Con_Printf ("qr editor: closed by a map change\n");
		QRE_StopEditor (false);
	}
}

void QR_Editor_Shutdown (void)
{
	// Always cancel and join background catalog/preview worker tasks even if
	// the editor already closed, so no worker can outlive teardown.
	QRE_TextureBrowserShutdownTasks ();

	// The host is going down without a session: the editor's own buffers (the
	// material snapshots and the preview pixels and their materials) go back
	// here, since QRE_StopEditor -- the usual owner of that teardown -- also
	// re-applies the touched materials and the renderer is what is leaving.
	if (qre.active)
	{
		QRE_TexturePreviewClear ();
		QRE_FreePreview ();
		QRE_FreeSnapshot ();
		QRE_FreeLightSnapshot ();
		QRE_ResetActions ();
		qre.active = false;
		qre.panel_open = false;
		qre.torch = false;
	}

	QR_GUI_Shutdown ();
}
