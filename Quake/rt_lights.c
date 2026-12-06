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

// rt_lights.c -- the dynamic lights of qray.lights.yaml (see rt_lights.h).
//
// The files are read once per map (the editor reloads them through its own
// session flow): the base directory's qray.lights.yaml first, then the running
// gamedir's, with a later file replacing the entries of an earlier one -- the
// same precedence the materials files have.

#include "quakedef.h"
#include "rt_material.h"
#include "rt_lights.h"
#include "rt_light_volume_local.h"
#include "rt_pkz.h"
#include "atomics.h"
#include "qr_editor.h"

#include <yaml.h>

#define RT_LIGHT_CAP RT_LIGHT_NAMES_MAX

extern cvar_t rt_cluster_dlights;

static rt_light_t rt_lights[RT_LIGHT_CAP];
static int        rt_light_count = 0;
static char       rt_light_inherited_names[RT_LIGHT_CAP][RT_LIGHT_NAME_MAX];
static int        rt_light_inherited_count = 0;
static qboolean   rt_light_initialized = false;

// The lights uploaded in the current frame (see RT_TRACK_Light): the counter is
// atomic because the uploads may come from the render tasks.
static rt_tracked_light_t rt_tracked[RT_TRACKED_LIGHTS_MAX];
static atomic_uint32_t    rt_tracked_count;

void RT_TRACK_BeginFrame(void)
{
    uint32_t tracked = Atomic_LoadUInt32(&rt_tracked_count);
    Atomic_StoreUInt32(&rt_tracked_count, 0);

    if (tracked > RT_TRACKED_LIGHTS_MAX)
        tracked = RT_TRACKED_LIGHTS_MAX;

    for (uint32_t i = 0; i < tracked; ++i)
        rt_tracked[i].ready = 0;
}

void RT_TRACK_Light(const vec3_t position, float radius, const vec3_t color,
                    uint64_t uniqueID, int kind, const char *name)
{
    uint32_t index = Atomic_AddUInt32(&rt_tracked_count, 1);
    rt_tracked_light_t *light;

    if (index >= RT_TRACKED_LIGHTS_MAX)
    {
        /* The editor reads this list for its wireframes and picking, so a light
           the list refused is one it cannot show or select. Say it once a run. */
        static qboolean warned;

        if (!warned)
        {
            Con_DWarning("RT: more than %d lights in one frame; the rest are not tracked "
                         "(the editor cannot show or pick them)\n", RT_TRACKED_LIGHTS_MAX);
            warned = true;
        }
        return;
    }

    light = &rt_tracked[index];
    VectorCopy(position, light->position);
    light->radius = radius;
    VectorCopy(color, light->color);
    light->uniqueID = uniqueID;
    light->kind = kind;
    q_strlcpy(light->name, name ? name : "", sizeof(light->name));
    // published last: a reader that sees the count (or the ready flag) sees the
    // fields too. The editor's readers also wait for the draw task that fills the
    // list when tasks are on (gl_screen.c), so the frame's list is complete.
    light->ready = 1;
}

const rt_tracked_light_t *RT_TRACK_Lights(int *outCount)
{
    uint32_t count = Atomic_LoadUInt32(&rt_tracked_count);

    if (count > RT_TRACKED_LIGHTS_MAX)
    {
        count = RT_TRACKED_LIGHTS_MAX;
    }
    if (outCount)
    {
        *outCount = (int)count;
    }
    return rt_tracked;
}

static const char *rt_light_header =
    "# Light definitions for the qray ray-traced renderer, one file per gamedir\n"
    "# (a mod's file overrides the id1 one). Two parts live here:\n"
    "#\n"
    "# * `qray_lights:` -- the per-emitter dynamic-light overrides. A light belongs to\n"
    "#   an emitter: the texture a model or a sprite draws (the same name\n"
    "#   qray.materials.yaml uses for it), the model of the entity that asked for\n"
    "#   a legacy dlight, or the classname of a map light entity -- classname\n"
    "#   entries apply where the legacy light system uploads those entities\n"
    "#   (rt_truelight 0); the editor itself runs on rt_truelight 1 and shows the\n"
    "#   lights that system builds.\n"
    "#     light_radius    -- the size of the light (rt_dlight_radius units)\n"
    "#     light_intensity -- the brightness of the light (a multiplier of its colour)\n"
    "#     light_offset    -- \"x y z\", the offset from the emitter's pivot point\n"
    "#     light_color     -- \"rrggbb\", an explicit colour for the light\n"
    "#     light_style     -- force a light style on the emitter, overriding its own\n"
    "#                        (\"none\" keeps the emitter's own style)\n"
    "#     force_rasterize -- draw the emitter in the rasterized path (material lights)\n"
    "#     group_edit      -- true (the default) when an edit of one light of the\n"
    "#                        group (the emitter's model) is written to all of them\n"
    "#   An emitter without an entry uses the global rt_dlight_* settings.\n"
    "#\n"
    "# * one section per level, named after the map (the file name without path or\n"
    "#   extension), with the custom dlights the level does not have, its sky settings\n"
    "#   and its fog. The `sky:` block carries the cvars the light editor's Global\n"
    "#   tab drives (rt_sky*, rt_sky_clouds_*, rt_sky_sun*, rt_sky_godrays*): a key\n"
    "#   it carries wins over the config's global value for as long as the level is\n"
    "#   loaded, the rest of the level follows the globals, and the config keeps the\n"
    "#   global values themselves. A density of 0 draws no fog; \"enabled: false\"\n"
    "#   renders no fog while the section's density and colour are kept for a later\n"
    "#   change:\n"
    "# start:\n"
    "#   sky:\n"
    "#     rt_sky_brightness: 2.5     # any cvar the Global tab drives\n"
    "#     rt_sky_sun: 0.8            # its value in the console's own text form\n"
    "#   fog:\n"
    "#     color: 8899aa          # rrggbb\n"
    "#     density: 1.5           # 0 turns the fog off\n"
    "#     enabled: true          # false renders no fog at all\n"
    "#   lights:\n"
    "#     - origin: 512 -256 64  # x y z, Quake units\n"
    "#       radius: 0.4          # rt_dlight_radius units, 0..10\n"
    "#       intensity: 1.0       # a multiplier of the colour\n"
    "#       color: ff9900        # rrggbb\n"
    "#       offset: 0 0 16       # optional shift from the origin\n"
    "#       spot: true           # optional: a cone instead of a sphere\n"
    "#       dir: 0 0 1           # the axis of the cone, X Y Z\n"
    "#       angle_inner: 0       # degrees, the cone's full-intensity core\n"
    "#       angle_outer: 30      # degrees, where the cone falls to nothing\n"
    "#       light_shafts: true   # draw the cone as volumetric shafts\n"
    "#       light_shafts_power: 1 # strength/opacity of this light's shafts\n"
    "#       light_shafts_distance: 0 # optional beam length in meters (0 = auto, 0.5..25)\n"
    "#       light_shafts_falloff: 1 # distance fade curve (0 = flat to end, 4 = steep)\n"
    "#       style: candle        # optional, a light style of the engine\n";

// The name the editor and the renderer agree on: the normalized texture name
// with a file extension stripped (a model skin keeps its ":frameN"). An
// instance key ("name#id") keeps its id and normalizes the name before it.
static void rt_light_norm(const char *name, char *out, size_t outsize)
{
    char  buf[RT_LIGHT_NAME_MAX];
    char *hash;
    char *dot;

    q_strlcpy(buf, name, sizeof(buf));
    hash = strchr(buf, '#');
    if (hash)
    {
        *hash = '\0';
    }

    RT_MAT_NormalizeName(buf, out, outsize);
    dot = strrchr(out, '.');
    if (dot && !strchr(dot, ':'))
    {
        *dot = '\0';
    }

    if (hash)
    {
        size_t len = strlen(out);

        if (len + 1 < outsize)
        {
            q_snprintf(out + len, outsize - len, "#%s", hash + 1);
        }
    }
}

static rt_light_t *rt_light_find_in(const char *normalized)
{
    int i;

    for (i = 0; i < rt_light_count; i++)
    {
        if (rt_lights[i].valid && !strcmp(rt_lights[i].name, normalized))
        {
            return &rt_lights[i];
        }
    }
    return NULL;
}

rt_light_t *RT_LIGHT_List(int *outCount)
{
    if (outCount)
    {
        *outCount = rt_light_count;
    }
    return rt_lights;
}

void RT_LIGHT_SetCount(int count)
{
    if (count < 0)
    {
        count = 0;
    }
    if (count > RT_LIGHT_CAP)
    {
        count = RT_LIGHT_CAP;
    }
    rt_light_count = count;
}

rt_light_t *RT_LIGHT_Find(const char *name)
{
    char normalized[RT_LIGHT_NAME_MAX];

    if (!rt_light_initialized || !name || !name[0])
    {
        return NULL;
    }
    rt_light_norm(name, normalized, sizeof(normalized));
    return rt_light_find_in(normalized);
}

rt_light_t *RT_LIGHT_Ensure(const char *name)
{
    rt_light_t *light;
    char        normalized[RT_LIGHT_NAME_MAX];

    if (!rt_light_initialized || !name || !name[0])
    {
        return NULL;
    }

    rt_light_norm(name, normalized, sizeof(normalized));
    light = rt_light_find_in(normalized);
    if (light)
    {
        return light;
    }
    if (rt_light_count >= RT_LIGHT_CAP)
    {
        return NULL;
    }

    light = &rt_lights[rt_light_count++];
    memset(light, 0, sizeof(*light));
    light->valid = true;
    light->group_edit = true; // part of its group until the flag says otherwise
    q_strlcpy(light->name, normalized, sizeof(light->name));
    return light;
}

void RT_LIGHT_MakeKey(const char *name, uint64_t uniqueID, char *out, size_t outsize)
{
    char normalized[RT_LIGHT_NAME_MAX];

    rt_light_norm(name, normalized, sizeof(normalized));
    q_snprintf(out, outsize, "%s#%llu", normalized, (unsigned long long)uniqueID);
}

rt_light_t *RT_LIGHT_FindInstance(const char *name, uint64_t uniqueID)
{
    char        key[RT_LIGHT_NAME_MAX];
    rt_light_t *light;

    if (!rt_light_initialized || !name || !name[0])
    {
        return NULL;
    }

    RT_LIGHT_MakeKey(name, uniqueID, key, sizeof(key));
    light = rt_light_find_in(key);
    return light ? light : RT_LIGHT_Find(name);
}

rt_light_t *RT_LIGHT_EnsureInstance(const char *name, uint64_t uniqueID)
{
    char key[RT_LIGHT_NAME_MAX];

    RT_LIGHT_MakeKey(name, uniqueID, key, sizeof(key));
    return RT_LIGHT_Ensure(key);
}

void RT_LIGHT_Remove(const char *name)
{
    char        normalized[RT_LIGHT_NAME_MAX];
    rt_light_t *light;
    int         index;

    if (!rt_light_initialized || !name || !name[0])
    {
        return;
    }

    rt_light_norm(name, normalized, sizeof(normalized));
    light = rt_light_find_in(normalized);
    if (!light)
    {
        return;
    }

    index = (int)(light - rt_lights);
    for (; index + 1 < rt_light_count; index++)
    {
        rt_lights[index] = rt_lights[index + 1];
    }
    rt_light_count--;
}

qboolean RT_LIGHT_HasFields(const rt_light_t *l)
{
    return l && (l->has_radius || l->has_intensity || l->has_offset || l->has_color ||
                 l->force_rasterize || l->has_style || l->has_spot || l->has_dir || l->has_angles ||
                 !l->group_edit);
}

qboolean RT_LIGHT_HasInheritedOverride(const char *name)
{
    char normalized[RT_LIGHT_NAME_MAX];
    int  i;

    if (!rt_light_initialized || !name || !name[0])
    {
        return false;
    }

    rt_light_norm(name, normalized, sizeof(normalized));
    for (i = 0; i < rt_light_inherited_count; i++)
    {
        if (!strcmp(rt_light_inherited_names[i], normalized))
        {
            return true;
        }
    }
    return false;
}

rt_light_t *RT_LIGHT_FindEmitter(const char *name, uint64_t uniqueID)
{
    char        base[RT_LIGHT_NAME_MAX];
    const char *colon;
    size_t      len;
    rt_light_t *light;

    light = RT_LIGHT_FindInstance(name, uniqueID);
    if (light || !name || !name[0])
    {
        return light;
    }

    colon = strchr(name, ':');
    if (!colon)
    {
        return NULL;
    }

    len = (size_t)(colon - name);
    if (len >= sizeof(base))
    {
        return NULL;
    }

    memcpy(base, name, len);
    base[len] = '\0';
    return RT_LIGHT_Find(base);
}

void RT_LIGHT_ResolveEmitter(const rt_emitter_light_t *emitter, rt_emitter_resolved_t *out)
{
    rt_light_t *ov = (emitter->name && emitter->name[0])
                         ? RT_LIGHT_FindEmitter(emitter->name, emitter->uniqueID)
                         : NULL;
    float       intensity = emitter->intensity;
    int         style = emitter->style;

    out->radius = emitter->radius;
    VectorCopy(emitter->color, out->color);
    VectorCopy(emitter->offset, out->offset);

    if (ov)
    {
        if (ov->has_radius)
        {
            out->radius = ov->radius;
        }
        if (ov->has_intensity)
        {
            intensity *= ov->intensity;
        }
        if (ov->has_offset)
        {
            VectorCopy(ov->offset, out->offset);
        }
        if (ov->has_color)
        {
            VectorCopy(ov->color, out->color);
        }
        if (ov->has_style)
        {
            style = ov->style;
        }
    }

    if (style >= 0)
    {
        const float style_scale = CLAMP(0.0f, (float)d_lightstylevalue[CLAMP(0, style, 255)] * (1.0f / 256.0f), 1.0f);

        intensity *= style_scale;
    }

    /* A light that comes from a model is as big as the model is: the emitter's
       radius -- or the entry's light_radius -- is the fraction of the model's
       own size the light takes, so a flame drawn large lights large. */
    if (emitter->modelSize > 0.0f)
    {
        out->radius *= emitter->modelSize;
    }

    VectorScale(out->color, intensity, out->color);
}

static void RT_FillSpotLightShafts(QrSpotLightUploadInfo *info, const rt_emitter_light_t *light)
{
    info->lightShafts = light->light_shafts ? 1 : 0;
    info->lightShaftsPower = q_max(0.0f, light->light_shafts_power);
    info->lightShaftsDistance = q_max(0.0f, light->light_shafts_distance);
    info->lightShaftsFalloff = q_max(0.01f, light->light_shafts_falloff);
}

static void RT_FillSphereLightShafts(QrSphericalLightUploadInfo *info, const rt_emitter_light_t *light)
{
    info->lightShafts = light->light_shafts ? 1 : 0;
    info->lightShaftsPower = q_max(0.0f, light->light_shafts_power);
    info->lightShaftsDistance = q_max(0.0f, light->light_shafts_distance);
    info->lightShaftsFalloff = q_max(0.01f, light->light_shafts_falloff);
}

void RT_LIGHT_Emit(const rt_emitter_light_t *emitter)
{
    if (!RT_LightBudgetTake (1))
    {
        return;
    }

    rt_emitter_resolved_t resolved;
    rt_emitter_light_t    light = *emitter;
    rt_light_t           *ov = (emitter->name && emitter->name[0])
                                   ? RT_LIGHT_FindEmitter(emitter->name, emitter->uniqueID)
                                   : NULL;
    vec3_t                position;

    /* The entry's cone: spot, angles and -- for a light of one entry alone -- the axis. A group
       entry carries the angles only, because the way a light of a model or a surface faces is
       its geometry's to say. */
    if (ov)
    {
        if (ov->has_spot)
        {
            light.spot = ov->spot;
        }
        if (ov->has_dir && !ov->group_edit)
        {
            VectorCopy(ov->dir, light.direction);
        }
        if (ov->has_angles)
        {
            light.angleInner = q_min(ov->angle_inner, ov->angle_outer) * 0.017453292519943295f;
            light.angleOuter = q_max(ov->angle_inner, ov->angle_outer) * 0.017453292519943295f;
        }
    }

    if (light.spot && DotProduct(light.direction, light.direction) <= 0.0f)
    {
        light.direction[0] = 0.0f;
        light.direction[1] = 0.0f;
        light.direction[2] = 1.0f;
    }

    RT_LIGHT_ResolveEmitter(emitter, &resolved);

    VectorAdd(emitter->position, resolved.offset, position);
    RT_FIXUP_LIGHT_INTENSITY(resolved.color, true);
    RT_KeepPointLightColor(resolved.color);

    if (light.spot && DotProduct(light.direction, light.direction) > 0.0f)
    {
        QrSpotLightUploadInfo info = {
            .uniqueID = emitter->uniqueID,
            .color = {resolved.color[0], resolved.color[1], resolved.color[2]},
            .position = {position[0], position[1], position[2]},
            .direction = {light.direction[0], light.direction[1], light.direction[2]},
            .radius = METRIC_TO_QUAKEUNIT(resolved.radius),
            .angleOuter = light.angleOuter,
            .angleInner = light.angleInner,
        };
        RT_FillSpotLightShafts(&info, &light);

        QrResult r = qrUploadSpotLight(vulkan_globals.instance, &info);
        QR_CHECK(r);
    }
    else
    {
        QrSphericalLightUploadInfo info = {
            .uniqueID = emitter->uniqueID,
            .color = {resolved.color[0], resolved.color[1], resolved.color[2]},
            .position = {position[0], position[1], position[2]},
            .radius = METRIC_TO_QUAKEUNIT(resolved.radius),
        };
        RT_FillSphereLightShafts(&info, &light);

        QrResult r = qrUploadSphericalLight(vulkan_globals.instance, &info);
        QR_CHECK(r);
    }

    RT_TRACK_Light(position, METRIC_TO_QUAKEUNIT(resolved.radius), resolved.color,
                   emitter->uniqueID, emitter->kind, emitter->name ? emitter->name : "");

    if (emitter->kind == RT_LIGHT_KIND_MAP || CVAR_TO_FLOAT(rt_cluster_dlights) != 0)
    {
        RT_ClusterLightAdd(emitter->uniqueID, position, RT_ClusterLightReach());
    }
}

const char *RT_LIGHT_Header(void)
{
    return rt_light_header;
}

void RT_LIGHT_WriteEntry(FILE *f, const rt_light_t *l)
{
    fprintf(f, "  - name: %s\n", l->name);
    if (l->has_radius)
    {
        fprintf(f, "    light_radius: %.6g\n", l->radius);
    }
    if (l->has_intensity)
    {
        fprintf(f, "    light_intensity: %.6g\n", l->intensity);
    }
    if (l->has_offset)
    {
        fprintf(f, "    light_offset: %.6g %.6g %.6g\n", l->offset[0], l->offset[1], l->offset[2]);
    }
    if (l->has_color)
    {
        fprintf(f, "    light_color: %02x%02x%02x\n",
                (int)(l->color[0] * 255.0f + 0.5f) & 0xff,
                (int)(l->color[1] * 255.0f + 0.5f) & 0xff,
                (int)(l->color[2] * 255.0f + 0.5f) & 0xff);
    }
    if (l->has_spot)
        fprintf(f, "    spot: %s\n", l->spot ? "true" : "false");
    if (l->has_dir)
        fprintf(f, "    dir: %.6g %.6g %.6g\n", l->dir[0], l->dir[1], l->dir[2]);
    if (l->has_angles)
    {
        fprintf(f, "    angle_inner: %.6g\n", l->angle_inner);
        fprintf(f, "    angle_outer: %.6g\n", l->angle_outer);
    }

    if (l->force_rasterize)
    {
        fprintf(f, "    force_rasterize: true\n");
    }
    if (l->has_style)
    {
        fprintf(f, "    light_style: %s\n", rt_custom_style_names[CLAMP(0, l->style, RT_CUSTOM_STYLE_COUNT - 1)]);
    }
    fprintf(f, "    group_edit: %s\n", l->group_edit ? "true" : "false");
}

// Trims a scalar: leading/trailing space and tab, and a pair of quotes.
static void rt_light_trim(char *text, size_t outsize)
{
    char *start = text;
    char *end;
    size_t len;

    while (*start == ' ' || *start == '\t')
    {
        start++;
    }
    end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
    {
        end--;
    }
    *end = '\0';

    len = (size_t)(end - start);
    if (len >= 2 && start[0] == '"' && start[len - 1] == '"')
    {
        start++;
        len -= 2;
        start[len] = '\0';
    }
    q_strlcpy(text, start, outsize);
}

// "rrggbb" (a leading # is accepted) -> rgb in 0..1.
static qboolean rt_light_parse_hex(const char *value, vec3_t out)
{
    int i, c;

    while (*value == ' ' || *value == '\t')
    {
        value++;
    }
    if (*value == '#')
    {
        value++;
    }
    if (strlen(value) != 6)
    {
        return false;
    }

    for (i = 0; i < 3; i++)
    {
        int hi = value[i * 2];
        int lo = value[i * 2 + 1];

        if (hi >= '0' && hi <= '9')       hi -= '0';
        else if (hi >= 'a' && hi <= 'f')  hi = hi - 'a' + 10;
        else if (hi >= 'A' && hi <= 'F')  hi = hi - 'A' + 10;
        else return false;

        if (lo >= '0' && lo <= '9')       lo -= '0';
        else if (lo >= 'a' && lo <= 'f')  lo = lo - 'a' + 10;
        else if (lo >= 'A' && lo <= 'F')  lo = lo - 'A' + 10;
        else return false;

        c = hi * 16 + lo;
        out[i] = (float)c / 255.0f;
    }
    return true;
}

static qboolean rt_light_parse_bool(const char *value)
{
    if (!q_strcasecmp(value, "true") || !q_strcasecmp(value, "yes") || !q_strcasecmp(value, "on"))
    {
        return true;
    }
    if (!q_strcasecmp(value, "false") || !q_strcasecmp(value, "no") || !q_strcasecmp(value, "off"))
    {
        return false;
    }
    return atoi(value) != 0;
}

static int RT_CustomStyleFromString(const char *s);

static qboolean rt_light_is_emitter_section_header(const char *p)
{
    const char *colon = strchr(p, ':');
    char        key[64];
    size_t      len;

    if (!colon)
    {
        return false;
    }
    len = (size_t)(colon - p);
    if (len >= sizeof(key))
    {
        return false;
    }
    memcpy(key, p, len);
    key[len] = '\0';
    rt_light_trim(key, sizeof(key));
    return (!q_strcasecmp(key, "qray_lights") || !q_strcasecmp(key, "lights")) ? true : false;
}

static int rt_light_parse_text(const char *text, int length)
{
    const char *cursor = text;
    const char *end = text + length;
    char        line[1024];
    rt_light_t *cur = NULL;
    qboolean    in_emitters = true;
    int         loaded = 0;

    if (length >= 3 &&
        (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF)
    {
        cursor += 3;
    }

    while (cursor < end)
    {
        const char *nl = memchr(cursor, '\n', (size_t)(end - cursor));
        size_t      n = nl ? (size_t)(nl - cursor) : (size_t)(end - cursor);

        if (n >= sizeof(line))
        {
            n = sizeof(line) - 1;
        }
        memcpy(line, cursor, n);
        line[n] = '\0';
        cursor = nl ? nl + 1 : end;

        const qboolean at_col0 = (line[0] != ' ' && line[0] != '\t');
        char          *p = line;
        char          *colon;

        while (*p == ' ' || *p == '\t')
        {
            p++;
        }
        if (*p == '#' || *p == '\0' || *p == '\r' || *p == '\n')
        {
            continue;
        }

        if (at_col0)
        {
            if (!strncmp(p, "- name:", 7) || !strncmp(p, "name:", 5))
            {
                in_emitters = true;
            }
            else if (!strncmp(p, "---", 3) || !strncmp(p, "...", 3))
            {
                cur = NULL;
                in_emitters = true;
                continue;
            }
            else if (rt_light_is_emitter_section_header(p))
            {
                in_emitters = true;
                cur = NULL;
                continue;
            }
            else
            {
                in_emitters = false;
                cur = NULL;
                continue;
            }
        }

        if (!in_emitters)
        {
            continue;
        }

        if (!strncmp(p, "- name:", 7) || !strncmp(p, "name:", 5))
        {
            char name[RT_LIGHT_NAME_MAX];

            p = strchr(p, ':') + 1;
            q_strlcpy(name, p, sizeof(name));
            rt_light_trim(name, sizeof(name));
            q_strlwr(name);
            if (name[0])
            {
                rt_light_t *light = rt_light_find_in(name);

                if (light)
                {
                    // a later file replaces the fields of the earlier entry
                    memset(light, 0, sizeof(*light));
                }
                else if (rt_light_count < RT_LIGHT_CAP)
                {
                    light = &rt_lights[rt_light_count++];
                    memset(light, 0, sizeof(*light));
                }
                else
                {
                    light = NULL;
                }

                if (light)
                {
                    light->valid = true;
                    light->group_edit = true; // the default: a light follows its group
                    q_strlcpy(light->name, name, sizeof(light->name));
                }
                cur = light;
                loaded++;
            }
            continue;
        }

        if (!cur)
        {
            continue;
        }

        colon = strchr(p, ':');
        if (!colon)
        {
            continue;
        }
        *colon = '\0';
        {
            char key[64];
            char value[256];

            q_strlcpy(key, p, sizeof(key));
            rt_light_trim(key, sizeof(key));
            q_strlcpy(value, colon + 1, sizeof(value));
            rt_light_trim(value, sizeof(value));

            if (!q_strcasecmp(key, "light_radius"))
            {
                cur->radius = (float)atof(value);
                cur->has_radius = true;
            }
            else if (!q_strcasecmp(key, "light_intensity"))
            {
                cur->intensity = (float)atof(value);
                cur->has_intensity = true;
            }
            else if (!q_strcasecmp(key, "light_color"))
            {
                vec3_t rgb;

                if (rt_light_parse_hex(value, rgb))
                {
                    VectorCopy(rgb, cur->color);
                    cur->has_color = true;
                }
            }
            else if (!q_strcasecmp(key, "force_rasterize"))
            {
                cur->force_rasterize = rt_light_parse_bool(value);
            }
            else if (!q_strcasecmp(key, "spot"))
            {
                cur->spot = rt_light_parse_bool(value);
                cur->has_spot = true;
            }
            else if (!q_strcasecmp(key, "dir"))
            {
                float x = 0.0f, y = 0.0f, z = 0.0f;

                if (sscanf(value, "%f %f %f", &x, &y, &z) == 3)
                {
                    cur->dir[0] = x;
                    cur->dir[1] = y;
                    cur->dir[2] = z;
                    cur->has_dir = true;
                }
            }
            else if (!q_strcasecmp(key, "angle_inner"))
            {
                cur->angle_inner = (float)atof(value);
                cur->has_angles = true;
            }
            else if (!q_strcasecmp(key, "angle_outer"))
            {
                cur->angle_outer = (float)atof(value);
                cur->has_angles = true;
            }
            else if (!q_strcasecmp(key, "light_style"))
            {
                if (!q_strcasecmp(value, "none") || !q_strcasecmp(value, "off") || !q_strcasecmp(value, "default"))
                {
                    cur->style = 0;
                    cur->has_style = false;
                }
                else
                {
                    cur->style = RT_CustomStyleFromString(value);
                    cur->has_style = true;
                }
            }
            else if (!q_strcasecmp(key, "group_edit"))
            {
                cur->group_edit = rt_light_parse_bool(value);
            }
            else if (!q_strcasecmp(key, "light_offset"))
            {
                float x = 0.0f, y = 0.0f, z = 0.0f;

                if (sscanf(value, "%f %f %f", &x, &y, &z) == 3)
                {
                    cur->offset[0] = x;
                    cur->offset[1] = y;
                    cur->offset[2] = z;
                    cur->has_offset = true;
                }
            }
        }
    }

    return loaded;
}

static int rt_light_load_file(const char *path)
{
    FILE   *f = fopen(path, "rb");
    long    size;
    size_t  got;
    char   *text;
    int     loaded;

    if (!f)
    {
        return 0;
    }

    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 8 * 1024 * 1024)
    {
        fclose(f);
        return 0;
    }

    text = (char *)Mem_Alloc((size_t)size);
    got = fread(text, 1, (size_t)size, f);
    fclose(f);
    loaded = rt_light_parse_text(text, (int)got);
    Mem_Free(text);
    return loaded;
}

// Collects com_searchpaths into lowest-to-highest precedence order: tail-to-head
// across roots/mods, with each directory's pak/pkz archives ordered before its
// loose directory so loose overrides win over shipped archives in the same root.
static searchpath_t **rt_light_build_searchpath_order(int *outCount)
{
    searchpath_t  *s;
    searchpath_t **rev;
    searchpath_t **prec;
    int            total = 0;
    int            idx = 0;
    int            i = 0;
    int            out = 0;

    for (s = com_searchpaths; s; s = s->next)
    {
        total++;
    }
    if (total == 0)
    {
        *outCount = 0;
        return NULL;
    }

    rev = (searchpath_t **)Mem_Alloc((size_t)total * sizeof(*rev));
    prec = (searchpath_t **)Mem_Alloc((size_t)total * sizeof(*prec));

    for (s = com_searchpaths; s; s = s->next)
    {
        rev[total - 1 - idx++] = s;
    }

    while (i < total)
    {
        if (!rev[i]->pack && !rev[i]->rt_pkz)
        {
            int j = i + 1;
            int k;

            while (j < total && (rev[j]->pack || rev[j]->rt_pkz))
            {
                j++;
            }
            for (k = i + 1; k < j; k++)
            {
                prec[out++] = rev[k];
            }
            prec[out++] = rev[i];
            i = j;
        }
        else
        {
            prec[out++] = rev[i++];
        }
    }

    Mem_Free(rev);
    *outCount = out;
    return prec;
}

static char *rt_light_read_pack_file(const pack_t *pak, const char *filename, int *outLen)
{
    int i;

    if (!pak || !filename || !filename[0])
    {
        return NULL;
    }

    for (i = 0; i < pak->numfiles; i++)
    {
        FILE  *f;
        char  *buf;
        size_t got;
        int    filelen;

        if (q_strcasecmp(pak->files[i].name, filename) != 0)
        {
            continue;
        }
        filelen = pak->files[i].filelen;
        if (filelen <= 0 || filelen > 8 * 1024 * 1024)
        {
            return NULL;
        }
        f = fopen(pak->filename, "rb");
        if (!f)
        {
            return NULL;
        }
        if (fseek(f, pak->files[i].filepos, SEEK_SET) != 0)
        {
            fclose(f);
            return NULL;
        }
        buf = (char *)Mem_Alloc((size_t)filelen + 1);
        got = fread(buf, 1, (size_t)filelen, f);
        fclose(f);
        if (outLen)
        {
            *outLen = (got > (size_t)filelen) ? filelen : (int)got;
        }
        return buf;
    }

    return NULL;
}

static void rt_light_load_pkz(const void *archive, const char *filename)
{
    int   len = 0;
    byte *buf = RT_PKZ_LoadFile(archive, filename, &len);

    if (!buf)
    {
        return;
    }

    if (len > 0)
    {
        int loaded = rt_light_parse_text((const char *)buf, len);
        if (loaded > 0)
        {
            Con_Printf("RT: loaded %d light overrides from %s\n", loaded, filename);
        }
    }
    Mem_Free(buf);
}

static void rt_light_load_pack(const pack_t *pak, const char *filename)
{
    int   len = 0;
    char *buf = rt_light_read_pack_file(pak, filename, &len);

    if (!buf)
    {
        return;
    }

    if (len > 0)
    {
        int loaded = rt_light_parse_text(buf, len);
        if (loaded > 0)
        {
            Con_Printf("RT: loaded %d light overrides from %s\n", loaded, filename);
        }
    }
    Mem_Free(buf);
}

static void rt_light_load_file_if_present(const char *path)
{
    if (Sys_FileTime(path) != -1)
    {
        int loaded = rt_light_load_file(path);

        if (loaded > 0)
        {
            Con_Printf("RT: loaded %d light overrides from %s\n", loaded, path);
        }
    }
}

static void rt_light_load_directory(const char *dir)
{
    char path[MAX_OSPATH];

    q_snprintf(path, sizeof(path), "%s/lights.yaml", dir);
    rt_light_load_file_if_present(path);

    q_snprintf(path, sizeof(path), "%s/qray.lights.yaml", dir);
    rt_light_load_file_if_present(path);
}

static void rt_light_snapshot_inherited(void)
{
    int i;

    rt_light_inherited_count = 0;
    for (i = 0; i < rt_light_count && rt_light_inherited_count < RT_LIGHT_CAP; i++)
    {
        if (!rt_lights[i].valid || !RT_LIGHT_HasFields(&rt_lights[i]))
        {
            continue;
        }
        rt_light_norm(rt_lights[i].name,
                      rt_light_inherited_names[rt_light_inherited_count],
                      sizeof(rt_light_inherited_names[0]));
        if (rt_light_inherited_names[rt_light_inherited_count][0])
        {
            rt_light_inherited_count++;
        }
    }
}

void RT_LIGHT_Reload(void)
{
    searchpath_t **prec;
    int            count = 0;
    int            i;
    int            kept = 0;

    if (!rt_light_initialized)
    {
        return;
    }

    rt_light_count = 0;
    rt_light_inherited_count = 0;

    prec = rt_light_build_searchpath_order(&count);
    for (i = 0; i < count; i++)
    {
        searchpath_t *s = prec[i];

        if (s->rt_pkz)
        {
            rt_light_load_pkz(s->rt_pkz, "lights.yaml");
            rt_light_load_pkz(s->rt_pkz, "qray.lights.yaml");
        }
        else if (s->pack)
        {
            rt_light_load_pack(s->pack, "lights.yaml");
            rt_light_load_pack(s->pack, "qray.lights.yaml");
        }
        else if (s->filename[0] && (!com_gamedir[0] || !COM_PathMatches(s->filename, com_gamedir)))
        {
            rt_light_load_directory(s->filename);
        }
    }
    if (prec)
    {
        Mem_Free(prec);
    }

    if (com_gamedir[0])
    {
        char path[MAX_OSPATH];

        // Legacy com_gamedir/lights.yaml sits below com_gamedir/qray.lights.yaml.
        q_snprintf(path, sizeof(path), "%s/lights.yaml", com_gamedir);
        rt_light_load_file_if_present(path);

        rt_light_snapshot_inherited();

        q_snprintf(path, sizeof(path), "%s/qray.lights.yaml", com_gamedir);
        rt_light_load_file_if_present(path);
    }
    else
    {
        rt_light_snapshot_inherited();
    }

    // Drop cleared entries (e.g. a mod's "- name: <emitter>\n  group_edit: true"
    // clearing an inherited override) so they do not shadow parent/group fallbacks.
    for (i = 0; i < rt_light_count; i++)
    {
        if (!rt_lights[i].valid || !RT_LIGHT_HasFields(&rt_lights[i]))
        {
            continue;
        }
        if (kept != i)
        {
            rt_lights[kept] = rt_lights[i];
        }
        kept++;
    }
    rt_light_count = kept;
}

void RT_LIGHT_Init(void)
{
    if (rt_light_initialized)
    {
        return;
    }
    rt_light_initialized = true;
    RT_LIGHT_Reload();
}

void RT_LIGHT_Shutdown(void)
{
    rt_light_initialized = false;
    rt_light_count = 0;
    rt_light_inherited_count = 0;
}

int RT_LIGHT_ReadNames(const char *path, char (*names)[RT_LIGHT_NAME_MAX], int max)
{
    FILE    *f = fopen(path, "r");
    char     line[1024];
    qboolean in_emitters = true;
    qboolean first_line = true;
    int      count = 0;

    if (!f)
    {
        return 0;
    }

    while (count < max && fgets(line, sizeof(line), f))
    {
        char    *start = line;
        char    *p;
        char     name[RT_LIGHT_NAME_MAX];
        qboolean at_col0;
        int      i, dup = 0;

        if (first_line)
        {
            first_line = false;
            if ((unsigned char)start[0] == 0xEF &&
                (unsigned char)start[1] == 0xBB &&
                (unsigned char)start[2] == 0xBF)
            {
                start += 3;
            }
        }

        at_col0 = (start[0] != ' ' && start[0] != '\t');
        p = start;

        while (*p == ' ' || *p == '\t')
        {
            p++;
        }
        if (*p == '#' || *p == '\0' || *p == '\r' || *p == '\n')
        {
            continue;
        }
        if (at_col0)
        {
            if (!strncmp(p, "- name:", 7) || !strncmp(p, "name:", 5))
            {
                in_emitters = true;
            }
            else if (!strncmp(p, "---", 3) || !strncmp(p, "...", 3))
            {
                in_emitters = true;
                continue;
            }
            else if (rt_light_is_emitter_section_header(p))
            {
                in_emitters = true;
                continue;
            }
            else
            {
                in_emitters = false;
                continue;
            }
        }
        if (!in_emitters)
        {
            continue;
        }
        if (strncmp(p, "- name:", 7) != 0 && strncmp(p, "name:", 5) != 0)
        {
            continue;
        }

        p = strchr(p, ':') + 1;
        q_strlcpy(name, p, sizeof(name));
        rt_light_trim(name, sizeof(name));
        q_strlwr(name);
        if (!name[0])
        {
            continue;
        }

        for (i = 0; i < count; i++)
        {
            if (!strcmp(names[i], name))
            {
                dup = 1;
            }
        }
        if (!dup)
        {
            q_strlcpy(names[count++], name, RT_LIGHT_NAME_MAX);
        }
    }

    fclose(f);
    return count;
}

qboolean RT_LIGHT_Write(const char *path, char (*names)[RT_LIGHT_NAME_MAX], int count)
{
    FILE *f;
    int   i, written = 0;

    if (!path || !names || count <= 0)
    {
        return false;
    }

    f = fopen(path, "w");
    if (!f)
    {
        Con_DWarning("RT light: cannot write %s\n", path);
        return false;
    }

    fprintf(f, "%s", rt_light_header);
    fprintf(f, "qray_lights:\n");

    for (i = 0; i < count; i++)
    {
        rt_light_t *light = rt_light_find_in(names[i]);

        if (RT_LIGHT_HasFields(light))
        {
            RT_LIGHT_WriteEntry(f, light);
            written++;
        }
    }

    if (written == 0)
    {
        fclose(f);
        remove(path); // an empty file is no file
        return false;
    }

    if (ferror(f) || fflush(f) != 0)
    {
        Con_DWarning("RT light: write error in %s\n", path);
        fclose(f);
        remove(path);
        return false;
    }

    fclose(f);
    Con_Printf("qr editor: wrote %d lights to %s\n", written, path);
    return true;
}

// ---------------------------------------------------------------------------
// Custom dlights: freely placed lights the editor authors, one section per level
// in <gamedir>/qray.lights.yaml. Only the current level's section is loaded.
// ---------------------------------------------------------------------------

const char *const rt_custom_style_names[RT_CUSTOM_STYLE_COUNT] = {
    "steady", "flicker", "slow strong pulse", "candle", "fast strobe", "gentle pulse",
    "flicker B", "candle B", "candle C", "slow strobe", "fluorescent", "slow pulse",
};

static rt_custom_light_t rt_custom_lights[RT_CUSTOM_LIGHTS_MAX];
static int               rt_custom_light_count;

// The fog of the loaded level section, and whether the file's fog has been
// pushed into the engine yet (it waits for the worldspawn keys, see
// RT_CustomLights_ApplyFog, and goes in once per map load).
static rt_custom_fog_t rt_custom_fog;
static qboolean        rt_custom_fog_applied;

void RT_CustomFog(rt_custom_fog_t *out)
{
    if (out)
        *out = rt_custom_fog;
}

void RT_CustomFogSet(const rt_custom_fog_t *fog)
{
    if (fog)
        rt_custom_fog = *fog;
    else
        memset(&rt_custom_fog, 0, sizeof(rt_custom_fog));
}

void RT_CustomLights_ApplyFog(void)
{
    if (!rt_custom_fog.has_fog || rt_custom_fog_applied)
        return;

    rt_custom_fog_applied = true;

    /* The section's "enabled" drives the fog_enabled cvar for the loaded map;
       the fog command below is the path the console and the editor's fog widget
       use, and it runs on the next command-buffer pump, after the worldspawn
       keys have been parsed, so the file's fog wins over the map's own. */
    if (rt_custom_fog.has_enabled)
        Cvar_SetROM("fog_enabled", rt_custom_fog.enabled ? "1" : "0");

    Cbuf_AddText(va("fog %f %f %f %f\n", rt_custom_fog.density,
                    CLAMP(0.0f, rt_custom_fog.color[0], 1.0f),
                    CLAMP(0.0f, rt_custom_fog.color[1], 1.0f),
                    CLAMP(0.0f, rt_custom_fog.color[2], 1.0f)));
}

rt_custom_light_t *RT_CustomLights(int *outCount)
{
    if (outCount)
        *outCount = rt_custom_light_count;
    return rt_custom_lights;
}

void RT_CustomLights_SetCount(int count)
{
    rt_custom_light_count = CLAMP(0, count, RT_CUSTOM_LIGHTS_MAX);
}

void RT_CustomLightValidate(rt_custom_light_t *light)
{
    if (light->spot && DotProduct(light->dir, light->dir) <= 0.0f)
    {
        light->dir[0] = 1.0f;
        light->dir[1] = light->dir[2] = 0.0f;
    }
    light->angle_outer = CLAMP(0.0f, light->angle_outer, 90.0f);
    light->angle_inner = CLAMP(0.0f, light->angle_inner, light->angle_outer);
}

rt_custom_light_t *RT_CustomLights_Ensure(void)
{
    rt_custom_light_t *l;

    if (rt_custom_light_count >= RT_CUSTOM_LIGHTS_MAX)
        return NULL;

    l = &rt_custom_lights[rt_custom_light_count++];
    memset(l, 0, sizeof(*l));
    l->radius = RT_CUSTOM_RADIUS_DEFAULT;
    l->intensity = RT_CUSTOM_INTENSITY_DEFAULT;
    l->color[0] = l->color[1] = l->color[2] = 1.0f;
    l->dir[0] = 1.0f;
    l->angle_outer = 30.0f;
    l->light_shafts_power = 1.0f;
    l->light_shafts_distance = 0.0f;
    l->light_shafts_falloff = 1.0f;
    return l;
}

void RT_CustomLights_Remove(int index)
{
    int i;

    if (index < 0 || index >= rt_custom_light_count)
        return;

    for (i = index; i + 1 < rt_custom_light_count; i++)
        rt_custom_lights[i] = rt_custom_lights[i + 1];

    rt_custom_light_count--;
}

// "maps/start.bsp" and "start" both name the level "start"; map names that
// contain dots (e.g. "ad_v1.8" / "maps/ad_v1.8.bsp") strip only a trailing ".bsp".
void RT_CustomLights_LevelKey(const char *mapname, char *out, size_t outsize)
{
    const char *base, *p;
    size_t      len;

    if (!out || outsize == 0)
        return;

    if (!mapname)
        mapname = "";

    base = mapname;
    for (p = mapname; *p; p++)
    {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }

    len = strlen(base);
    if (len >= 4 && !q_strcasecmp(base + len - 4, ".bsp"))
        len -= 4;
    if (len >= outsize)
        len = outsize - 1;

    memcpy(out, base, len);
    out[len] = 0;
    q_strlwr(out);
}

static int RT_CustomStyleFromString(const char *s)
{
    int i;

    for (i = 0; i < RT_CUSTOM_STYLE_COUNT; i++)
    {
        if (!q_strcasecmp(s, rt_custom_style_names[i]))
            return i;
    }
    return CLAMP(0, atoi(s), RT_CUSTOM_STYLE_COUNT - 1);
}

static qboolean RT_CustomColorFromString(const char *s, vec3_t out)
{
    unsigned r, g, b;

    while (*s == ' ' || *s == '#' || *s == '\t')
        s++;

    if (strlen(s) != 6 || sscanf(s, "%2x%2x%2x", &r, &g, &b) != 3)
        return false;

    out[0] = r / 255.0f;
    out[1] = g / 255.0f;
    out[2] = b / 255.0f;
    return true;
}

static qboolean RT_CustomBoolFromString(const char *s, qboolean *out);

static void RT_CustomParseLightShaftField(rt_custom_light_t *l, const char *key, const char *val)
{
    if (!q_strcasecmp(key, "light_shafts"))
    {
        qboolean shafts;

        if (RT_CustomBoolFromString(val, &shafts))
            l->light_shafts = shafts;
        return;
    }
    if (!q_strcasecmp(key, "light_shafts_power"))
        l->light_shafts_power = CLAMP(0.0f, (float)atof(val), 16.0f);
    else if (!q_strcasecmp(key, "light_shafts_distance"))
        l->light_shafts_distance = CLAMP(0.0f, (float)atof(val), 25.0f);
    else if (!q_strcasecmp(key, "light_shafts_falloff"))
        l->light_shafts_falloff = CLAMP(0.0f, (float)atof(val), 4.0f);
}

// One light of a "lights:" sequence (and of the old plain-sequence form, where
// the level key maps straight to the lights). False when the list is full, so
// the caller stops reading the section.
static qboolean RT_CustomParseLight(yaml_document_t *document, yaml_node_t *node, const char *level)
{
    rt_custom_light_t *l;
    yaml_node_pair_t  *field;

    if (!node || node->type != YAML_MAPPING_NODE)
        return true;

    l = RT_CustomLights_Ensure();
    if (!l)
    {
        Con_DWarning("RT custom light: '%s' lists more than %d lights; the rest of the section is ignored\n",
                     level, RT_CUSTOM_LIGHTS_MAX);
        return false;
    }

    for (field = node->data.mapping.pairs.start; field < node->data.mapping.pairs.top; field++)
    {
        yaml_node_t *fk = yaml_document_get_node(document, field->key);
        yaml_node_t *fv = yaml_document_get_node(document, field->value);
        char         fkb[64], fvb[256];

        if (!fk || !fv || fk->type != YAML_SCALAR_NODE || fv->type != YAML_SCALAR_NODE)
            continue;
        if (fk->data.scalar.length >= sizeof(fkb) || fv->data.scalar.length >= sizeof(fvb))
            continue;

        memcpy(fkb, fk->data.scalar.value, fk->data.scalar.length);
        fkb[fk->data.scalar.length] = 0;
        memcpy(fvb, fv->data.scalar.value, fv->data.scalar.length);
        fvb[fv->data.scalar.length] = 0;

        if (!q_strcasecmp(fkb, "origin"))
            sscanf(fvb, "%f %f %f", &l->origin[0], &l->origin[1], &l->origin[2]);
        else if (!q_strcasecmp(fkb, "offset"))
        {
            if (sscanf(fvb, "%f %f %f", &l->offset[0], &l->offset[1], &l->offset[2]) == 3)
                l->has_offset = true;
        }
        else if (!q_strcasecmp(fkb, "radius"))
            l->radius = (float)atof(fvb);
        else if (!q_strcasecmp(fkb, "intensity"))
            l->intensity = (float)atof(fvb);
        else if (!q_strcasecmp(fkb, "color"))
            RT_CustomColorFromString(fvb, l->color);
        else if (!q_strcasecmp(fkb, "style"))
            l->style = RT_CustomStyleFromString(fvb);
        else if (!q_strcasecmp(fkb, "spot"))
        {
            qboolean spot;

            if (RT_CustomBoolFromString(fvb, &spot))
                l->spot = spot;
        }
        else if (!q_strcasecmp(fkb, "dir"))
            sscanf(fvb, "%f %f %f", &l->dir[0], &l->dir[1], &l->dir[2]);
        else if (!q_strcasecmp(fkb, "angle_inner"))
            l->angle_inner = (float)atof(fvb);
        else if (!q_strcasecmp(fkb, "angle_outer"))
            l->angle_outer = (float)atof(fvb);
        else
            RT_CustomParseLightShaftField(l, fkb, fvb);
    }

    RT_CustomLightValidate(l);
    return true;
}

static void RT_CustomParseLights(yaml_document_t *document, yaml_node_t *node, const char *level)
{
    yaml_node_item_t *item;

    if (!node || node->type != YAML_SEQUENCE_NODE)
        return;

    for (item = node->data.sequence.items.start; item < node->data.sequence.items.top; item++)
    {
        if (!RT_CustomParseLight(document, yaml_document_get_node(document, *item), level))
            break;
    }
}

// "true"/"false" (any case) and 1/0: the forms the file's booleans take. False
// when the text is neither, so the caller can leave the value unset.
static qboolean RT_CustomBoolFromString(const char *s, qboolean *out)
{
    while (*s == ' ' || *s == '\t')
        s++;

    if (!q_strcasecmp(s, "true") || !strcmp(s, "1"))
    {
        *out = true;
        return true;
    }
    if (!q_strcasecmp(s, "false") || !strcmp(s, "0"))
    {
        *out = false;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// The level's sky, sun and cloud settings. The cvars the light editor's Global
// tab drives are managed here as two sets: the globals (the config's values,
// which every level shares) and the level's own (the level's "sky:" block). The
// active set drives the cvars: a loaded level drives its own where the block
// authors a key and the globals elsewhere, and the editor's scope switch swaps
// the sets on screen. The config always carries the globals, so one level's
// block never leaks into another level's defaults.
// ---------------------------------------------------------------------------

static const char *const rt_sky_names[] = {
    "rt_sky", "rt_sky_brightness", "rt_sky_light_mult", "rt_sky_color",
    "rt_sky_ambient_lod", "rt_sky_nee", "rt_physical_sky",
    "rt_sky_clouds", "rt_sky_clouds_color", "rt_sky_clouds_alpha",
    "rt_sky_clouds_coverage", "rt_sky_clouds_density", "rt_sky_clouds_speed",
    "rt_sky_clouds_quality", "rt_sky_clouds_height", "rt_sky_clouds_thickness",
    "rt_physical_sun", "rt_sky_sun", "rt_sky_sun_disc", "rt_sky_sun_color",
    "rt_sky_sun_size", "rt_sky_sun_pitch", "rt_sky_sun_yaw",
    "rt_sky_godrays", "rt_sky_godrays_intensity", "rt_sky_godrays_sky_threshold",
    "rt_sky_time_enable", "rt_sky_time", "rt_sky_time_speed",
    "rt_sky_latitude", "rt_sky_azimuth",
    "rt_sky_atmosphere_density", "rt_sky_mie", "rt_sky_ozone",
    "rt_sky_stars_enable", "rt_sky_stars_density", "rt_sky_stars",
    "rt_sky_moon", "rt_sky_moon_color", "rt_sky_moon_size", "rt_sky_moon_phase",
    "rt_sky_cirrus", "rt_sky_cirrus_coverage", "rt_sky_cirrus_density",
    "rt_sky_cirrus_height", "rt_sky_cirrus_speed",
    "rt_sky_cosmic_preset", "rt_sky_cosmic_style", "rt_sky_cosmic_intensity",
    "rt_sky_cosmic_seed", "rt_sky_cosmic_scale",
    "rt_sky_cosmic_color1", "rt_sky_cosmic_color2", "rt_sky_space_factor",
    "rt_sky_planet", "rt_sky_planet_type", "rt_sky_planet_size",
    "rt_sky_planet_pitch", "rt_sky_planet_yaw",
    "rt_sky_planet_rings", "rt_sky_planet_ring_tilt",
};

#define RT_SKY_COUNT (int)(sizeof(rt_sky_names) / sizeof(rt_sky_names[0]))
#define RT_SKY_VALUE_MAX 96

// The globals and the level's own set, and which of the two drives the cvars.
static char     rt_sky_globals[RT_SKY_COUNT][RT_SKY_VALUE_MAX];
static qboolean rt_sky_globals_ready;
static char     rt_sky_level_values[RT_SKY_COUNT][RT_SKY_VALUE_MAX];
static qboolean rt_sky_level_set[RT_SKY_COUNT];
static qboolean rt_sky_level_mode;
static qboolean rt_sky_level_block;
static qboolean rt_sky_session_active;

// The block the parser just read, applied once the whole file has been loaded.
static int  rt_sky_parsed_count;
static int  rt_sky_parsed_index[RT_SKY_COUNT];
static char rt_sky_parsed_value[RT_SKY_COUNT][RT_SKY_VALUE_MAX];

// The editor session's snapshot of the state above (disk baseline, restored on
// Exit without Save).
static char     rt_sky_session_globals[RT_SKY_COUNT][RT_SKY_VALUE_MAX];
static char     rt_sky_session_values[RT_SKY_COUNT][RT_SKY_VALUE_MAX];
static qboolean rt_sky_session_set[RT_SKY_COUNT];
static qboolean rt_sky_session_globals_ready;
static qboolean rt_sky_session_block;

// The editor session's Cancel checkpoint (updated on Apply, leaving the disk
// baseline above intact).
static char     rt_sky_checkpoint_globals[RT_SKY_COUNT][RT_SKY_VALUE_MAX];
static char     rt_sky_checkpoint_values[RT_SKY_COUNT][RT_SKY_VALUE_MAX];
static qboolean rt_sky_checkpoint_set[RT_SKY_COUNT];
static qboolean rt_sky_checkpoint_globals_ready;
static qboolean rt_sky_checkpoint_level_mode;
static qboolean rt_sky_checkpoint_block;

static int RT_SkySettings_Index(const char *name)
{
    int i;

    if (!name)
        return -1;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        if (!q_strcasecmp(name, rt_sky_names[i]))
            return i;
    }

    return -1;
}

static const char *RT_SkySettings_Live(int index)
{
    cvar_t *var = Cvar_FindVar(rt_sky_names[index]);

    return (var && var->string) ? var->string : "";
}

static void RT_SkySettings_SetCvar(int index, const char *value)
{
    if (!value)
        return;
    if (strcmp(RT_SkySettings_Live(index), value))
        QR_Editor_HostCvarSet(rt_sky_names[index], value);
}

static void RT_SkySettings_CaptureGlobals(void)
{
    int i;

    for (i = 0; i < RT_SKY_COUNT; i++)
        q_strlcpy(rt_sky_globals[i], RT_SkySettings_Live(i), RT_SKY_VALUE_MAX);

    rt_sky_globals_ready = true;
}

// The value the config carries: the global wherever the level's own set owns
// the live cvar, the live value itself where the globals do (a session that
// edits them is editing the config's values), and the captured global for a
// loaded level's block.
static const char *RT_SkySettings_ConfigValue(const cvar_t *var)
{
    const int index = RT_SkySettings_Index(var ? var->name : NULL);

    if (index < 0 || !rt_sky_globals_ready)
        return NULL;
    if (rt_sky_session_active && !rt_sky_level_mode)
        return NULL;
    if (rt_sky_session_active && rt_sky_level_mode)
        return rt_sky_globals[index];
    if (rt_sky_level_set[index])
        return rt_sky_globals[index];

    return NULL;
}

// The active set drives the cvars.
static void RT_SkySettings_ApplyScope(void)
{
    int i;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        const char *value = rt_sky_globals[i];

        if (rt_sky_level_mode && rt_sky_level_set[i])
            value = rt_sky_level_values[i];

        RT_SkySettings_SetCvar(i, value);
    }
}

// The live cvars belong to the active set: an edit lands in the set it was made
// in, and a value the level's set does not need anymore stops being part of it.
void RT_SkySettings_CaptureScope(void)
{
    int i;

    if (!rt_sky_globals_ready)
        RT_SkySettings_CaptureGlobals();

    if (!rt_sky_level_mode)
    {
        for (i = 0; i < RT_SKY_COUNT; i++)
            q_strlcpy(rt_sky_globals[i], RT_SkySettings_Live(i), RT_SKY_VALUE_MAX);

        return;
    }

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        const char *live = RT_SkySettings_Live(i);

        if (strcmp(live, rt_sky_globals[i]))
        {
            q_strlcpy(rt_sky_level_values[i], live, RT_SKY_VALUE_MAX);
            rt_sky_level_set[i] = true;
        }
        else
        {
            rt_sky_level_set[i] = false;
        }
    }
}

// The block the parser read becomes the level's own set, and the level drives
// the cvars: loading a map is the level's scope.
void RT_SkySettings_ApplyParsed(void)
{
    int i;

    if (!rt_sky_globals_ready)
    {
        RT_SkySettings_CaptureGlobals();
    }
    else if (!rt_sky_session_active)
    {
        // Refresh globals from live cvars for every key not overridden by the
        // previous level's sky block, so Options/console edits persist across maps.
        for (i = 0; i < RT_SKY_COUNT; i++)
        {
            if (!rt_sky_level_set[i])
                q_strlcpy(rt_sky_globals[i], RT_SkySettings_Live(i), RT_SKY_VALUE_MAX);
        }
    }

    Cvar_SetConfigValueProvider(RT_SkySettings_ConfigValue);

    for (i = 0; i < RT_SKY_COUNT; i++)
        rt_sky_level_set[i] = false;

    for (i = 0; i < rt_sky_parsed_count; i++)
    {
        rt_sky_level_set[rt_sky_parsed_index[i]] = true;
        q_strlcpy(rt_sky_level_values[rt_sky_parsed_index[i]], rt_sky_parsed_value[i], RT_SKY_VALUE_MAX);
    }

    rt_sky_level_block = (rt_sky_parsed_count > 0) ? true : false;
    rt_sky_level_mode = true;
    RT_SkySettings_ApplyScope();
}

qboolean RT_SkySettings_IsManaged(const char *cvar)
{
    return (RT_SkySettings_Index(cvar) >= 0) ? true : false;
}

qboolean RT_SkySettings_LevelHasBlock(void)
{
    return rt_sky_level_block;
}

// The editor's "Global settings" box: swapping the scope takes whatever the
// live cvars carry into the set they were edited in and puts the other set on
// screen, so switching between global and local shows the values of each.
void RT_SkySettings_SetScope(qboolean level)
{
    RT_SkySettings_CaptureScope();
    rt_sky_level_mode = level;
    RT_SkySettings_ApplyScope();
}

void RT_SkySettings_SetScopeNoCapture(qboolean level)
{
    if (!rt_sky_globals_ready)
        RT_SkySettings_CaptureGlobals();
    rt_sky_level_mode = level;
    RT_SkySettings_ApplyScope();
}

qboolean RT_SkySettings_IsLevelScope(void)
{
    return rt_sky_level_mode;
}

const char *RT_SkySettings_ActiveBaseline(const char *cvar)
{
    int index;

    if (!rt_sky_session_active)
        return NULL;

    index = RT_SkySettings_Index(cvar);
    if (index < 0)
        return NULL;

    if (!rt_sky_level_mode)
        return rt_sky_session_globals_ready ? rt_sky_session_globals[index] : NULL;

    if (rt_sky_session_set[index])
        return rt_sky_session_values[index];

    return rt_sky_session_globals_ready ? rt_sky_session_globals[index] : NULL;
}

// Whether this session changed the level's "sky:" block (either editing values
// in level scope, or switching to global scope to drop an existing level block).
// Pure global-scope edits when the level has no block return false.
qboolean RT_SkySettings_LevelDirty(void)
{
    int i;

    if (!rt_sky_session_active)
        return false;

    if (!rt_sky_level_mode)
        return rt_sky_session_block ? true : false;

    if (rt_sky_session_block != rt_sky_level_block)
        return true;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        if (rt_sky_session_set[i] != rt_sky_level_set[i])
            return true;
        if (rt_sky_level_set[i] && strcmp(rt_sky_session_values[i], rt_sky_level_values[i]))
            return true;
    }

    return false;
}

// Whether this session changed the global (config.cfg) sky settings.
qboolean RT_SkySettings_GlobalDirty(void)
{
    int i;

    if (!rt_sky_session_active)
        return false;

    if (rt_sky_session_globals_ready != rt_sky_globals_ready)
        return true;

    if (!rt_sky_session_globals_ready)
        return false;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        if (strcmp(rt_sky_session_globals[i], rt_sky_globals[i]))
            return true;
    }

    return false;
}

// Whether this session changed the sky settings (either level or global).
qboolean RT_SkySettings_SessionDirty(void)
{
    return (RT_SkySettings_LevelDirty() || RT_SkySettings_GlobalDirty()) ? true : false;
}

// The level's block as the session writes it: its own set, which the capture
// above has just brought up to date with the live cvars.
int RT_SkySettings_WriteLevel(FILE *f)
{
    int i, written = 0;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        if (!rt_sky_level_set[i] || !rt_sky_level_values[i][0])
            continue;

        if (written == 0)
            fprintf(f, "  sky:\n");

        fprintf(f, "    %s: %s\n", rt_sky_names[i], rt_sky_level_values[i]);
        written++;
    }

    return written;
}

static void RT_SkySettings_SaveCheckpointState(void)
{
    int i;

    rt_sky_checkpoint_globals_ready = rt_sky_globals_ready;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        q_strlcpy(rt_sky_checkpoint_globals[i], rt_sky_globals[i], RT_SKY_VALUE_MAX);
        q_strlcpy(rt_sky_checkpoint_values[i], rt_sky_level_values[i], RT_SKY_VALUE_MAX);
        rt_sky_checkpoint_set[i] = rt_sky_level_set[i];
    }

    rt_sky_checkpoint_block = rt_sky_level_block;
    rt_sky_checkpoint_level_mode = rt_sky_level_mode;
}

void RT_SkySettings_BeginSession(void)
{
    int i;

    rt_sky_session_globals_ready = rt_sky_globals_ready;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        q_strlcpy(rt_sky_session_globals[i], rt_sky_globals[i], RT_SKY_VALUE_MAX);
        q_strlcpy(rt_sky_session_values[i], rt_sky_level_values[i], RT_SKY_VALUE_MAX);
        rt_sky_session_set[i] = rt_sky_level_set[i];
    }

    rt_sky_session_block = rt_sky_level_block;
    RT_SkySettings_SaveCheckpointState();
    rt_sky_session_active = true;
}

void RT_SkySettings_CheckpointSession(void)
{
    if (!rt_sky_session_active)
        return;

    RT_SkySettings_CaptureScope();
    RT_SkySettings_SaveCheckpointState();
}

void RT_SkySettings_RestoreCheckpoint(void)
{
    int i;

    if (!rt_sky_session_active)
        return;

    rt_sky_globals_ready = rt_sky_checkpoint_globals_ready;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        q_strlcpy(rt_sky_globals[i], rt_sky_checkpoint_globals[i], RT_SKY_VALUE_MAX);
        q_strlcpy(rt_sky_level_values[i], rt_sky_checkpoint_values[i], RT_SKY_VALUE_MAX);
        rt_sky_level_set[i] = rt_sky_checkpoint_set[i];
    }

    rt_sky_level_block = rt_sky_checkpoint_block;
    rt_sky_level_mode = rt_sky_checkpoint_level_mode;

    if (rt_sky_globals_ready)
        RT_SkySettings_ApplyScope();
}

// Discard, or an editor closed without saving: the snapshot comes back, and the
// level's own set is what drives a loaded level again.
void RT_SkySettings_EndSession(void)
{
    int i;

    if (!rt_sky_session_active)
        return;

    rt_sky_globals_ready = rt_sky_session_globals_ready;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        q_strlcpy(rt_sky_globals[i], rt_sky_session_globals[i], RT_SKY_VALUE_MAX);
        q_strlcpy(rt_sky_level_values[i], rt_sky_session_values[i], RT_SKY_VALUE_MAX);
        rt_sky_level_set[i] = rt_sky_session_set[i];
    }

    rt_sky_level_block = rt_sky_session_block;
    rt_sky_level_mode = true;
    rt_sky_session_active = false;

    RT_SkySettings_ApplyScope();
}

// The session was saved: what the save carried becomes the state. A save in
// global scope drops the level's own set with the file's block; a save in level
// scope keeps exactly the entries the file now holds.
void RT_SkySettings_CommitSession(qboolean global_scope)
{
    int i;

    RT_SkySettings_CaptureScope();

    rt_sky_level_block = false;

    for (i = 0; i < RT_SKY_COUNT; i++)
    {
        if (global_scope)
            rt_sky_level_set[i] = false;
        else if (rt_sky_level_set[i])
            rt_sky_level_block = true;
    }

    rt_sky_level_mode = true;
    rt_sky_session_active = false;
}

// The live values become the globals (the editor's Reset).
void RT_SkySettings_AdoptGlobals(void)
{
    RT_SkySettings_CaptureGlobals();
}

// The "sky:" block of a level section: one entry per cvar the light editor's
// Global tab drives (see rt_sky_names), the value in the same text form the
// console takes. A name the list does not know is ignored.
static void RT_CustomParseSky(yaml_document_t *document, yaml_node_t *node)
{
    yaml_node_pair_t *field;

    if (!node || node->type != YAML_MAPPING_NODE)
        return;

    for (field = node->data.mapping.pairs.start; field < node->data.mapping.pairs.top; field++)
    {
        yaml_node_t *fk = yaml_document_get_node(document, field->key);
        yaml_node_t *fv = yaml_document_get_node(document, field->value);
        char         fkb[96], fvb[RT_SKY_VALUE_MAX];
        int          index;

        if (!fk || !fv || fk->type != YAML_SCALAR_NODE || fv->type != YAML_SCALAR_NODE)
            continue;
        if (fk->data.scalar.length >= sizeof(fkb) || fv->data.scalar.length >= sizeof(fvb))
            continue;

        memcpy(fkb, fk->data.scalar.value, fk->data.scalar.length);
        fkb[fk->data.scalar.length] = 0;
        memcpy(fvb, fv->data.scalar.value, fv->data.scalar.length);
        fvb[fv->data.scalar.length] = 0;

        index = RT_SkySettings_Index(fkb);
        if (index < 0 || rt_sky_parsed_count >= RT_SKY_COUNT)
            continue;

        rt_light_trim(fvb, sizeof(fvb));
        rt_sky_parsed_index[rt_sky_parsed_count] = index;
        q_strlcpy(rt_sky_parsed_value[rt_sky_parsed_count], fvb, RT_SKY_VALUE_MAX);
        rt_sky_parsed_count++;
    }
}

// The "fog:" block of a level section: colour ("rrggbb"), density (>= 0) and
// the optional "enabled" (true/false, 1/0).
static void RT_CustomParseFog(yaml_document_t *document, yaml_node_t *node)
{
    rt_custom_fog_t  fog;
    yaml_node_pair_t *field;

    if (!node || node->type != YAML_MAPPING_NODE)
        return;

    memset(&fog, 0, sizeof(fog));
    fog.has_fog = true;
    fog.color[0] = fog.color[1] = fog.color[2] = 1.0f;

    for (field = node->data.mapping.pairs.start; field < node->data.mapping.pairs.top; field++)
    {
        yaml_node_t *fk = yaml_document_get_node(document, field->key);
        yaml_node_t *fv = yaml_document_get_node(document, field->value);
        char         fkb[64], fvb[256];

        if (!fk || !fv || fk->type != YAML_SCALAR_NODE || fv->type != YAML_SCALAR_NODE)
            continue;
        if (fk->data.scalar.length >= sizeof(fkb) || fv->data.scalar.length >= sizeof(fvb))
            continue;

        memcpy(fkb, fk->data.scalar.value, fk->data.scalar.length);
        fkb[fk->data.scalar.length] = 0;
        memcpy(fvb, fv->data.scalar.value, fv->data.scalar.length);
        fvb[fv->data.scalar.length] = 0;

        if (!q_strcasecmp(fkb, "color"))
            RT_CustomColorFromString(fvb, fog.color);
        else if (!q_strcasecmp(fkb, "density"))
            fog.density = q_max(0.0f, (float)atof(fvb));
        else if (!q_strcasecmp(fkb, "enabled"))
        {
            qboolean enabled;

            if (RT_CustomBoolFromString(fvb, &enabled))
            {
                fog.has_enabled = true;
                fog.enabled = enabled;
            }
        }
    }

    RT_CustomFogSet(&fog);
}

typedef struct rt_parsed_local_vol_s
{
    float    origin[3];
    float    half_extents[3];
    float    bounds;
    qboolean has_origin;
    qboolean has_half;
    qboolean enabled;
} rt_parsed_local_vol_t;

static qboolean RT_ParseVec3Text(const char *val, float out_vec[3])
{
    char       *end = NULL;
    const char *cur = val;

    for (int axis = 0; axis < 3; axis++)
    {
        out_vec[axis] = strtof(cur, &end);
        if (end == cur)
            return false;
        cur = end;
    }
    return true;
}

static void RT_CopyYamlScalarString(const yaml_node_t *node, char *dst, size_t dst_cap)
{
    size_t len = node->data.scalar.length;
    if (len >= dst_cap)
        len = dst_cap - 1u;
    for (size_t i = 0u; i < len; i++)
        dst[i] = (char)node->data.scalar.value[i];
    dst[len] = 0;
}

static void RT_ApplyLocalVolumeField(const char *key, const char *val, rt_parsed_local_vol_t *out)
{
    if (!q_strcasecmp(key, "origin") && RT_ParseVec3Text(val, out->origin))
        out->has_origin = true;
    else if ((!q_strcasecmp(key, "half_extents") || !q_strcasecmp(key, "halfextents")) &&
             RT_ParseVec3Text(val, out->half_extents))
        out->has_half = true;
    else if (!q_strcasecmp(key, "bounds"))
        out->bounds = (float)atof(val);
    else if (!q_strcasecmp(key, "enabled"))
        (void)RT_CustomBoolFromString(val, &out->enabled);
}

static void RT_CustomParseLocalVolumeEntry(yaml_document_t *document, yaml_node_t *item)
{
    yaml_node_pair_t     *field;
    rt_parsed_local_vol_t parsed = {
        { 0.0f, 0.0f, 0.0f }, { 160.0f, 160.0f, 120.0f }, 0.0f, false, false, true
    };

    if (!item || item->type != YAML_MAPPING_NODE)
        return;

    for (field = item->data.mapping.pairs.start; field < item->data.mapping.pairs.top; field++)
    {
        yaml_node_t *fk = yaml_document_get_node(document, field->key);
        yaml_node_t *fv = yaml_document_get_node(document, field->value);
        char         fkb[64], fvb[256];

        if (!fk || !fv || fk->type != YAML_SCALAR_NODE || fv->type != YAML_SCALAR_NODE)
            continue;
        if (fk->data.scalar.length >= sizeof(fkb) || fv->data.scalar.length >= sizeof(fvb))
            continue;

        RT_CopyYamlScalarString(fk, fkb, sizeof(fkb));
        RT_CopyYamlScalarString(fv, fvb, sizeof(fvb));
        RT_ApplyLocalVolumeField(fkb, fvb, &parsed);
    }

    if (!parsed.has_origin || !parsed.enabled)
        return;

    if (!parsed.has_half && parsed.bounds > 0.0f)
        (void)RT_LightVolumeLocalAdd(parsed.origin, parsed.bounds);
    else
        (void)RT_LightVolumeLocalAddBox(parsed.origin, parsed.half_extents);
}

static void RT_CustomParseLocalVolumes(yaml_document_t *document, yaml_node_t *node)
{
    yaml_node_item_t *item;

    RT_LightVolumeLocalSetHasSavedBlock(1);
    if (!node || node->type != YAML_SEQUENCE_NODE)
        return;

    for (item = node->data.sequence.items.start; item < node->data.sequence.items.top; item++)
        RT_CustomParseLocalVolumeEntry(document, yaml_document_get_node(document, *item));
}

static void RT_CustomDispatchLevelField(yaml_document_t *doc, const char *name, yaml_node_t *fv,
                                        const char *level)
{
    if (!q_strcasecmp(name, "fog"))
        RT_CustomParseFog(doc, fv);
    else if (!q_strcasecmp(name, "sky"))
        RT_CustomParseSky(doc, fv);
    else if (!q_strcasecmp(name, "lights"))
        RT_CustomParseLights(doc, fv, level);
    else if (!q_strcasecmp(name, "local_volumes"))
        RT_CustomParseLocalVolumes(doc, fv);
}

// A level section is either a mapping of "fog:" and "lights:" (the form the
// editor writes) or, from the older files, a plain sequence of lights.
static void RT_CustomLightsParse(const char *filebuf, int len, const char *level)
{
    yaml_parser_t   parser;
    yaml_document_t document;
    yaml_node_t    *root;
    yaml_node_pair_t *pair;

    if (!filebuf || len <= 0 || !yaml_parser_initialize(&parser))
        return;

    yaml_parser_set_input_string(&parser, (const unsigned char *)filebuf, (size_t)len);

    if (yaml_parser_load(&parser, &document))
    {
        root = yaml_document_get_root_node(&document);

        for (pair = (root && root->type == YAML_MAPPING_NODE) ? root->data.mapping.pairs.start : NULL;
             pair && pair < root->data.mapping.pairs.top; pair++)
        {
            yaml_node_t *k = yaml_document_get_node(&document, pair->key);
            yaml_node_t *v = yaml_document_get_node(&document, pair->value);
            char         key[128];

            if (!k || !v || k->type != YAML_SCALAR_NODE)
                continue;
            if (k->data.scalar.length >= sizeof(key))
                continue;

            memcpy(key, k->data.scalar.value, k->data.scalar.length);
            key[k->data.scalar.length] = 0;
            if (q_strcasecmp(key, level))
                continue;

            if (v->type == YAML_SEQUENCE_NODE)
            {
                RT_CustomParseLights(&document, v, level);
            }
            else if (v->type == YAML_MAPPING_NODE)
            {
                yaml_node_pair_t *field;

                for (field = v->data.mapping.pairs.start; field < v->data.mapping.pairs.top; field++)
                {
                    yaml_node_t *fk = yaml_document_get_node(&document, field->key);
                    yaml_node_t *fv = yaml_document_get_node(&document, field->value);
                    char         fkb[64];

                    if (!fk || !fv || fk->type != YAML_SCALAR_NODE)
                        continue;
                    if (fk->data.scalar.length >= sizeof(fkb))
                        continue;

                    memcpy(fkb, fk->data.scalar.value, fk->data.scalar.length);
                    fkb[fk->data.scalar.length] = 0;
                    RT_CustomDispatchLevelField(&document, fkb, fv, level);
                }
            }

            break;
        }

        yaml_document_delete(&document);
    }

    yaml_parser_delete(&parser);
}

static qboolean rt_custom_load_text(const char *text, int len, const char *level)
{
    if (!text || len <= 0)
        return false;

    RT_CustomLightsParse(text, len, level);
    return (rt_custom_light_count > 0 || rt_custom_fog.has_fog || rt_sky_parsed_count > 0 ||
            RT_LightVolumeLocalHasSavedBlock())
               ? true
               : false;
}

static qboolean rt_custom_load_stream(FILE *f, const char *level)
{
    long     size;
    char    *text;
    size_t   got;
    qboolean found;

    if (!f)
        return false;

    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size <= 0 || size > 8 * 1024 * 1024)
        return false;

    text = (char *)Mem_Alloc((size_t)size + 1);
    got = fread(text, 1, (size_t)size, f);

    found = rt_custom_load_text(text, (got > (size_t)size) ? (int)size : (int)got, level);
    Mem_Free(text);
    return found;
}

static qboolean rt_custom_load_file(const char *path, const char *level)
{
    FILE     *f = fopen(path, "rb");
    qboolean  found;

    if (!f)
        return false;

    found = rt_custom_load_stream(f, level);
    fclose(f);
    return found;
}

static qboolean rt_custom_load_dir(const char *dir, const char *level)
{
    char path[MAX_OSPATH];

    if (!dir || !dir[0])
        return false;

    q_snprintf(path, sizeof(path), "%s/qray.lights.yaml", dir);
    if (rt_custom_load_file(path, level))
        return true;

    q_snprintf(path, sizeof(path), "%s/qray/lights.yaml", dir);
    return rt_custom_load_file(path, level);
}

static qboolean rt_custom_load_pkz(const void *archive, const char *name, const char *level)
{
    int      len = 0;
    byte    *buf = RT_PKZ_LoadFile(archive, name, &len);
    qboolean found;

    if (!buf)
        return false;

    found = rt_custom_load_text((const char *)buf, len, level);
    Mem_Free(buf);
    return found;
}

static qboolean rt_custom_load_pack(const pack_t *pak, const char *name, const char *level)
{
    int      len = 0;
    char    *buf = rt_light_read_pack_file(pak, name, &len);
    qboolean found;

    if (!buf)
        return false;

    found = rt_custom_load_text(buf, len, level);
    Mem_Free(buf);
    return found;
}

void RT_CustomLights_ChangeMap(const char *mapname)
{
    char           level[64];
    qboolean       found = false;
    searchpath_t **prec;
    int            count = 0;
    int            i;

    rt_custom_light_count = 0;
    RT_CustomFogSet(NULL);
    rt_custom_fog_applied = false;
    rt_sky_parsed_count = 0;
    RT_LightVolumeLocalReset();

    if (!mapname || !mapname[0] || (!com_gamedir[0] && !com_searchpaths))
    {
        RT_SkySettings_ApplyParsed();
        return;
    }

    RT_CustomLights_LevelKey(mapname, level, sizeof(level));

    // Highest-to-lowest precedence: active com_gamedir loose files first, then
    // remaining search paths (mods, roots, pak and pkz archives) until a section
    // for this level is actually found.
    if (com_gamedir[0])
    {
        found = rt_custom_load_dir(com_gamedir, level);
    }

    if (!found)
    {
        prec = rt_light_build_searchpath_order(&count);
        for (i = count - 1; i >= 0 && !found; i--)
        {
            searchpath_t *s = prec[i];

            if (s->rt_pkz)
            {
                if (rt_custom_load_pkz(s->rt_pkz, "qray.lights.yaml", level) ||
                    rt_custom_load_pkz(s->rt_pkz, "qray/lights.yaml", level))
                {
                    found = true;
                }
            }
            else if (s->pack)
            {
                if (rt_custom_load_pack(s->pack, "qray.lights.yaml", level) ||
                    rt_custom_load_pack(s->pack, "qray/lights.yaml", level))
                {
                    found = true;
                }
            }
            else if (s->filename[0] && (!com_gamedir[0] || !COM_PathMatches(s->filename, com_gamedir)))
            {
                if (rt_custom_load_dir(s->filename, level))
                {
                    found = true;
                }
            }
        }
        if (prec)
        {
            Mem_Free(prec);
        }
    }

    RT_SkySettings_ApplyParsed();

    if (rt_custom_light_count > 0 || rt_custom_fog.has_fog || rt_sky_parsed_count > 0)
        Con_Printf("qr custom lights: %d light(s)%s%s on '%s'\n",
                   rt_custom_light_count, rt_custom_fog.has_fog ? " and a fog" : "",
                   (rt_sky_parsed_count > 0) ? " and sky settings" : "", level);
}

static void RT_CustomWriteFloatLine(FILE *f, const char *key, float value)
{
    char line[96];

    q_snprintf(line, sizeof(line), "      %s: %.6g\n", key, value);
    fputs(line, f);
}

static void RT_CustomWriteLightShafts(FILE *f, const rt_custom_light_t *l)
{
    if (l->light_shafts)
        fputs("      light_shafts: true\n", f);
    if (l->light_shafts_power != 1.0f)
        RT_CustomWriteFloatLine(f, "light_shafts_power", l->light_shafts_power);
    if (l->light_shafts_distance > 0.0f)
        RT_CustomWriteFloatLine(f, "light_shafts_distance", l->light_shafts_distance);
    if (l->light_shafts_falloff != 1.0f)
        RT_CustomWriteFloatLine(f, "light_shafts_falloff", l->light_shafts_falloff);
}

void RT_CustomLights_WriteEntry(FILE *f, const rt_custom_light_t *l)
{
    fprintf(f, "    - origin: %.6g %.6g %.6g\n", l->origin[0], l->origin[1], l->origin[2]);

    if (l->has_offset)
        fprintf(f, "      offset: %.6g %.6g %.6g\n", l->offset[0], l->offset[1], l->offset[2]);

    fprintf(f, "      radius: %.6g\n", l->radius);

    if (l->intensity != RT_CUSTOM_INTENSITY_DEFAULT)
        fprintf(f, "      intensity: %.6g\n", l->intensity);

    fprintf(f, "      color: %02x%02x%02x\n",
            (int)(CLAMP(0.0f, l->color[0], 1.0f) * 255.0f + 0.5f) & 0xff,
            (int)(CLAMP(0.0f, l->color[1], 1.0f) * 255.0f + 0.5f) & 0xff,
            (int)(CLAMP(0.0f, l->color[2], 1.0f) * 255.0f + 0.5f) & 0xff);

    if (l->spot)
    {
        fprintf(f, "      spot: true\n");
        fprintf(f, "      dir: %.6g %.6g %.6g\n", l->dir[0], l->dir[1], l->dir[2]);
        fprintf(f, "      angle_inner: %.6g\n", l->angle_inner);
        fprintf(f, "      angle_outer: %.6g\n", l->angle_outer);
        RT_CustomWriteLightShafts(f, l);
    }

    if (l->style > 0)
        fprintf(f, "      style: %s\n", rt_custom_style_names[CLAMP(0, l->style, RT_CUSTOM_STYLE_COUNT - 1)]);
}
