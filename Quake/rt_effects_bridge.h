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

// rt_effects_bridge.h -- the C face of the SDK's sprite & level effects runtime
// for the Quake host. Values crossing this boundary are in Quake units; the bridge
// converts to the SDK's meters (and back for callbacks), so the engine side never
// handles meters. No engine headers are included here.

#ifndef RT_EFFECTS_BRIDGE_H
#define RT_EFFECTS_BRIDGE_H

#include <qray/qray.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rtfx_observation_s
{
    const char *asset;           // model name, e.g. "progs/s_steam.spr"
    uint64_t    instance_id;
    float       origin[3];       // Quake units
    float       prev_origin[3];
    float       prev_dt;         // seconds, 0 = unknown
    float       forward[3];      // zero vector = none
    float       wall_normal[3];  // zero vector = none
    float       radius;          // Quake units
    float       alpha;
    uint32_t    frame;
    uint32_t    cluster;
    int         is_static;
} rtfx_observation_t;

typedef struct rtfx_entity_observation_s
{
    const char *classname;
    const char *model;
    uint64_t    instance_id;
    float       origin[3];       // Quake units
    float       prev_origin[3];  // Quake units
    float       velocity[3];     // Quake units / s
    float       forward[3];      // unit basis
    float       left[3];
    float       up[3];
    float       surface_normal[3];
    float       radius;          // Quake units
    float       prev_dt;         // seconds, 0 = unknown
    uint32_t    cluster;
    int         has_prev_origin;
    int         transform_valid;
    int         is_static;
} rtfx_entity_observation_t;

typedef struct rtfx_event_trigger_s
{
    const char *event_name;
    const char *classname;
    const char *model;
    float       origin[3];       // Quake units
    float       direction[3];
    float       normal[3];
    float       scale;
    uint32_t    cluster;
} rtfx_event_trigger_t;

typedef struct rtfx_site_s
{
    int         kind;            // 0 sprite, 1 nozzle, 2 custom
    uint64_t    id;
    char        asset[64];
    float       origin[3];       // Quake units
    float       direction[3];
    int         active;
    int         hidden;
} rtfx_site_t;

typedef int      (*rtfx_point_in_solid_fn) (const float pos[3]);   // Quake units
typedef uint32_t (*rtfx_cluster_at_fn) (const float pos[3]);       // Quake units

void RTFX_Init (rtfx_point_in_solid_fn solid, rtfx_cluster_at_fn cluster);
void RTFX_Shutdown (void);

// Clears loaded per-level effects & resets runtime state at the start of map load.
void RTFX_ClearLevel (void);
// Parses `<level>: effects:` from `qray.lights.yaml` via QuakeRaySDK (`qray/level_effects.h`).
// Returns 1 when an `effects:` block was found for `level`, 0 otherwise.
int  RTFX_LoadLevelLightsYaml (const char *text, size_t length, const char *level);
// Recomputes cluster assignments once `cl.worldmodel` is ready.
void RTFX_RefreshClusters (void);
void RTFX_Reset (void);

// Lock-free: reads immutable atomic snapshots without acquiring locks. Safe from
// parallel entity draw tasks.
int  RTFX_ShouldHide (const char *asset, uint64_t instance_id, const float origin[3],
                      int *keep_light);
int  RTFX_NeedsObservation (const char *asset, uint64_t instance_id, const float origin[3]);
int  RTFX_HasActiveEffects (void);
int  RTFX_ObserveClassicParticle (double sim_time, const float origin[3]);

// One frame: Quake-unit observations in, the effects of the frame uploaded to
// `instance`. cam_origin is in Quake units.
typedef struct rtfx_frame_desc_s
{
	double                           sim_time;
	float                            dt;
	int                              frozen;
	const float                     *cam_origin;
	const rtfx_observation_t        *obs;
	size_t                           count;
	const rtfx_entity_observation_t *entity_obs;
	size_t                           entity_count;
} rtfx_frame_desc_t;

void RTFX_Frame (QrInstance instance, double sim_time, float dt, int frozen,
                 const float cam_origin[3], const rtfx_observation_t *obs, size_t count);
void RTFX_FrameEx (QrInstance instance, const rtfx_frame_desc_t *desc);
void RTFX_ClearGpu (QrInstance instance);

// Entity & Event FX (`qray.effects.yaml` via `qray/entity_effects.h`).
void   RTFX_ClearEntityEffects (void);
int    RTFX_AddEntityEffectsBaseYaml (const char *text, size_t length);
void   RTFX_SetEntityEffectsWatchPaths (const char *const *paths, size_t count);
size_t RTFX_ReloadEntityEffects (void);
int    RTFX_PollEntityEffectsHotReload (double sim_time);
int    RTFX_HasActiveEntityEffects (void);
int    RTFX_HasEntityWatchPaths (void);
int    RTFX_ShouldHideEntity (const char *classname, const char *model, int *keep_light);
int    RTFX_NeedsEntityObservation (const char *classname, const char *model);
void   RTFX_TriggerEvent (double sim_time, const rtfx_event_trigger_t *trigger);
void   RTFX_EntityStats (size_t *out_bindings, size_t *out_emitters, size_t *out_puffs,
                         size_t *out_distortions, size_t *out_lights);

// Collects distortion primitives in Quake units for `QR_QuakeUploadDistortions`
// (`position`, `radius`, `height` scaled from meters by 40x; `axis` kept in meters).
uint32_t RTFX_CollectDistortions (QrDistortionPrimitive *out, uint32_t max_count,
                                  uint32_t seed_base, int include_sprite_emitters);

size_t RTFX_Sites (rtfx_site_t *out, size_t max_count);
size_t RTFX_LivePuffs (void);

#ifdef __cplusplus
}
#endif

#endif /* RT_EFFECTS_BRIDGE_H */
