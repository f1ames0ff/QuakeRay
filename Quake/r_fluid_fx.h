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

#ifndef R_FLUID_FX_H
#define R_FLUID_FX_H

#include <qray/qray.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct entity_s entity_t;

void R_FluidFX_Init (void);
void R_FluidFX_OnMapLoad (void);
void R_FluidFX_Clear (void);
void R_FluidFX_BeginFrame (void);
void R_FluidFX_TrackEntity (int entnum, const entity_t *ent);
void R_FluidFX_CheckAxeSplash (void);
void R_FluidFX_OnHitscanTrace (const float start[3], const float end[3], float size_scale, float impact_energy);
void R_FluidFX_OnGunshot (const float hit_pos[3], int count);
void R_FluidFX_OnSpikeImpact (const float pos[3], int super_spike);
void R_FluidFX_OnProjectileImpact (const float pos[3], float size_scale, float impact_energy);
void R_FluidFX_OnBeam (const float start[3], const float end[3]);
void R_FluidFX_OnExplosion (const float org[3], float radius, int is_tar);
void R_FluidFX_OnLavaSplash (const float org[3]);

#ifdef __cplusplus
}
#endif

#endif /* R_FLUID_FX_H */
