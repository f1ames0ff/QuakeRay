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

#pragma once

#include <qray/qray.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS (-1)
#define RT_LIGHT_VOLUME_LOCAL_ERR_FULL   (-2)
#define RT_LIGHT_VOLUME_LOCAL_ERR_ORIGIN (-3)

typedef struct rt_light_volume_local_s
{
	float origin[3];
	float bounds;
	float half_extents[3];
} rt_light_volume_local_t;

int                            RT_LightVolumeLocalAdd (const float origin[3], float bounds);
int                            RT_LightVolumeLocalAddBox (const float origin[3], const float half_extents[3]);
void                           RT_LightVolumeLocalReset (void);
void                           RT_LightVolumeLocalSetHasSavedBlock (int has_saved_block);
int                            RT_LightVolumeLocalHasSavedBlock (void);
int                            RT_LightVolumeLocalAutoGenerate (const QrLocalLightVolumeGenInfo *gen_info);
int                            RT_LightVolumeLocalCount (void);
const rt_light_volume_local_t *RT_LightVolumeLocalGet (int index);
void                           RT_LightVolumeLocalFill (QrDrawFrameIlluminationParams *params);

#ifdef __cplusplus
}
#endif
