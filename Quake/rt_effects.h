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

// rt_effects.h -- replaces sprite effects (steam jets, smoke, sparks, flames) by
// volumetric smoke and GPU particles, driven by `<level>: effects:` in `qray.lights.yaml`.
// The simulation and YAML schema live in the SDK (`qray/sprite_effects.h`,
// `qray/level_effects.h`); this file is the engine side.

#ifndef RT_EFFECTS_H
#define RT_EFFECTS_H

#include "quakedef.h"

void RT_Effects_Init (void);
void RT_Effects_Shutdown (void);

// Resets live runtime emitters/puffs for the newly loaded map and refreshes BSP
// clusters while preserving level effects parsed in `RT_CustomLights_ChangeMap`.
void RT_Effects_NewMap (const char *mapname);

// True when the sprite is replaced and must not be drawn. Lock-free: called from the
// parallel entity draw tasks. *keep_light is set when its material light stays.
qboolean RT_Effects_ShouldHideSprite (const entity_t *e, int entuniqueid, qboolean *keep_light);
qboolean RT_Effects_ShouldHideEntity (const entity_t *e, qboolean *keep_light);
qboolean RT_Effects_ObserveClassicParticle (const vec3_t org);
void     RT_Effects_TriggerEvent (const char *event_name, const char *classname, const char *model,
                                  const vec3_t origin, const vec3_t normal);

// Once per frame, from the single-threaded flush task: observes every visible
// sprite and entity, advances the effects and uploads them.
void RT_Effects_UploadFrame (void);

#endif /* RT_EFFECTS_H */
