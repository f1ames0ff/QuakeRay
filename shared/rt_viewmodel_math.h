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

#ifndef RT_VIEWMODEL_MATH_H
#define RT_VIEWMODEL_MATH_H

#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#define RT_WEAPON_SCALE_MIN             0.25f
#define RT_WEAPON_SCALE_MAX             3.0f
#define RT_WEAPON_OFFSET_MAX            40.0f
#define RT_WEAPON_ANGLE_MAX             45.0f
#define RT_WEAPON_FOVSCALE_MIN          0.25f
#define RT_WEAPON_FOVSCALE_MAX          3.0f
#define RT_WEAPON_WIDE_MIN              0.5f
#define RT_WEAPON_WIDE_MAX              2.5f
#define RT_WEAPON_VARIANT_CLASSIC       0
#define RT_WEAPON_VARIANT_ENHANCED      1
#define RT_WEAPON_VARIANT_COUNT         2
#define RT_WEAPON_PROJ_MAX_DIST         64.0f
#define RT_WEAPON_PROJ_MIN_FWD          (-16.0f)
#define RT_WEAPON_PROJ_BLEND_SEC        0.14
#define RT_WEAPON_LOCAL_FIRE_WINDOW_SEC 0.18

typedef struct
{
    float scale;            /* strictly uniform 3D scale [0.25, 3.0] */
    float offset[3];        /* [forward, right, up] in unscaled Quake units */
    float angles[3];        /* [pitch, yaw, roll] in degrees; default 0,0,0 */
    float muzzle_offset[3]; /* [forward, right, up] visual muzzle tweak in world units */
    float fov_scale;        /* <= 0 inherits global rt_viewm_fovscale, else [0.25, 3.0] */
    float wide;             /* <= 0 inherits global rt_viewm_wide, else [0.5, 2.5] */
} rt_weapon_pose_t;

static inline int RT_WeaponNormalizeMode (int pos_mode)
{
    return (pos_mode == 1) ? 1 : 0;
}

static inline int RT_WeaponNormalizeVariant (int variant)
{
    return (variant == RT_WEAPON_VARIANT_ENHANCED) ? RT_WEAPON_VARIANT_ENHANCED : RT_WEAPON_VARIANT_CLASSIC;
}

static inline const char *RT_WeaponVariantName (int variant)
{
    return (variant == RT_WEAPON_VARIANT_ENHANCED) ? "enhanced" : "classic";
}

static inline const char *RT_WeaponModeName (int pos_mode)
{
    return (pos_mode == 1) ? "modern" : "classic";
}

static inline float RT_WeaponClampF (float v, float lo, float hi, float fallback)
{
    if (!isfinite (v))
        return fallback;
    if (v < lo)
        return lo;
    return v > hi ? hi : v;
}

static inline rt_weapon_pose_t RT_WeaponPoseDefault (int pos_mode)
{
    rt_weapon_pose_t p = {0};
    if (pos_mode == 1)
    {
        p.scale = 1.15f;
        p.offset[1] = 2.5f;
    }
    else
    {
        p.scale = 1.0f;
    }
    return p;
}

static inline void RT_WeaponPoseClamp (rt_weapon_pose_t *p)
{
    if (p == NULL)
        return;

    p->scale = RT_WeaponClampF (p->scale, RT_WEAPON_SCALE_MIN, RT_WEAPON_SCALE_MAX, 1.0f);
    for (int i = 0; i < 3; i++)
    {
        p->offset[i] = RT_WeaponClampF (p->offset[i], -RT_WEAPON_OFFSET_MAX, RT_WEAPON_OFFSET_MAX, 0.0f);
        p->angles[i] = RT_WeaponClampF (p->angles[i], -RT_WEAPON_ANGLE_MAX, RT_WEAPON_ANGLE_MAX, 0.0f);
        p->muzzle_offset[i] = RT_WeaponClampF (p->muzzle_offset[i], -RT_WEAPON_OFFSET_MAX, RT_WEAPON_OFFSET_MAX, 0.0f);
    }

    p->fov_scale = (!isfinite (p->fov_scale) || p->fov_scale <= 0.0f)
                       ? 0.0f
                       : RT_WeaponClampF (p->fov_scale, RT_WEAPON_FOVSCALE_MIN, RT_WEAPON_FOVSCALE_MAX, 0.0f);
    p->wide = (!isfinite (p->wide) || p->wide <= 0.0f)
                  ? 0.0f
                  : RT_WeaponClampF (p->wide, RT_WEAPON_WIDE_MIN, RT_WEAPON_WIDE_MAX, 0.0f);
}

static inline float RT_WeaponEffectiveFovScale (float pose_fov_scale, float global_fov_scale)
{
    if (isfinite (pose_fov_scale) && pose_fov_scale > 0.0f)
        return pose_fov_scale;
    return global_fov_scale;
}

static inline float RT_WeaponEffectiveWide (float pose_wide, float global_wide)
{
    if (isfinite (pose_wide) && pose_wide > 0.0f)
        return pose_wide;
    return global_wide;
}

static inline void RT_WeaponExtractStem (const char *path, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0)
        return;
    out[0] = '\0';
    if (path == NULL || path[0] == '\0')
        return;

    const char *base = path;
    for (const char *p = path; *p != '\0'; p++)
    {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }

    const char *dot = strrchr (base, '.');
    size_t      len = (dot != NULL) ? (size_t)(dot - base) : strlen (base);
    if (len >= out_size)
        len = out_size - 1;

    for (size_t i = 0; i < len; i++)
        out[i] = (char)tolower ((unsigned char)base[i]);
    out[len] = '\0';
}

static inline int RT_WeaponStrCaseEq (const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        if (tolower ((unsigned char)a[i]) != tolower ((unsigned char)b[i]))
            return 0;
        if (a[i] == '\0')
            return 1;
    }
    return 1;
}

static inline int RT_WeaponMatchScore (const char *stem, const char *entry_name)
{
    if (stem == NULL || entry_name == NULL || stem[0] == '\0' || entry_name[0] == '\0')
        return 0;

    const size_t stem_len = strlen (stem);
    const size_t entry_len = strlen (entry_name);

    if (entry_len > 1 && entry_name[entry_len - 1] == '*')
    {
        const size_t prefix_len = entry_len - 1;
        if (stem_len >= prefix_len && RT_WeaponStrCaseEq (stem, entry_name, prefix_len))
            return 1;
        return 0;
    }

    if (stem_len == entry_len && RT_WeaponStrCaseEq (stem, entry_name, entry_len))
        return 2;

    return 0;
}

static inline int RT_WeaponProjectileSpawnMatch (const float delta[3], const float fwd[3], double time_since_local_fire)
{
    if (delta == NULL || fwd == NULL)
        return 0;
    if (time_since_local_fire < 0.0 || time_since_local_fire > RT_WEAPON_LOCAL_FIRE_WINDOW_SEC)
        return 0;

    const float dist_sq = delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
    if (dist_sq >= RT_WEAPON_PROJ_MAX_DIST * RT_WEAPON_PROJ_MAX_DIST)
        return 0;

    const float fwd_dot = delta[0] * fwd[0] + delta[1] * fwd[1] + delta[2] * fwd[2];
    return fwd_dot >= RT_WEAPON_PROJ_MIN_FWD ? 1 : 0;
}

static inline float RT_WeaponProjectileBlendFactor (double elapsed, double duration)
{
    if (duration <= 0.0 || elapsed < 0.0 || elapsed >= duration)
        return 0.0f;
    return 1.0f - (float)(elapsed / duration);
}

#endif
