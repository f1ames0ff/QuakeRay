/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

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

#ifndef RT_WEAPON_FX_H
#define RT_WEAPON_FX_H

#include "quakedef.h"

void     RT_WeaponFX_Init (void);
void     RT_WeaponFX_Clear (void);
void     RT_WeaponFX_InvalidateGeomCache (void);
void     RT_WeaponFX_Update (void);
void     RT_WeaponFX_CaptureViewmodelMuzzle (const qmodel_t *model, const aliashdr_t *hdr, const QrTransform *transform);
qboolean RT_WeaponFX_GetActiveMuzzleLocal (vec3_t out_cam_fru);
qboolean RT_WeaponFX_BuildHeatedVertices (const qmodel_t *model, const aliashdr_t *hdr, const QrVertex *poseVerts,
                                          int numVerts, int firstVert, const QrVertex **outVerts);
qboolean RT_WeaponFX_GetHeatHaze (vec3_t outOrigin, float *outRadius, float *outHeight, float *outStrength);

#endif /* RT_WEAPON_FX_H */
