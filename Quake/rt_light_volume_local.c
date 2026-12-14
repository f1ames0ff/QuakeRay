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

#include "rt_light_volume_local.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

static rt_light_volume_local_t rt_light_volume_locals[QR_LIGHT_VOLUME_MAX_LOCAL];
static int                     rt_light_volume_local_count;
static int                     rt_light_volume_has_saved_block;

int RT_LightVolumeLocalAddBox (const float origin[3], const float half_extents[3])
{
	if (half_extents == NULL ||
	    !isfinite (half_extents[0]) || !(half_extents[0] > 0.0f) ||
	    !isfinite (half_extents[1]) || !(half_extents[1] > 0.0f) ||
	    !isfinite (half_extents[2]) || !(half_extents[2] > 0.0f))
	{
		return RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS;
	}

	if (origin == NULL || !isfinite (origin[0]) || !isfinite (origin[1]) || !isfinite (origin[2]))
	{
		return RT_LIGHT_VOLUME_LOCAL_ERR_ORIGIN;
	}

	if (rt_light_volume_local_count >= QR_LIGHT_VOLUME_MAX_LOCAL)
	{
		return RT_LIGHT_VOLUME_LOCAL_ERR_FULL;
	}

	float max_half = half_extents[0];
	if (half_extents[1] > max_half)
		max_half = half_extents[1];
	if (half_extents[2] > max_half)
		max_half = half_extents[2];

	const int slot = rt_light_volume_local_count++;
	rt_light_volume_locals[slot].origin[0] = origin[0];
	rt_light_volume_locals[slot].origin[1] = origin[1];
	rt_light_volume_locals[slot].origin[2] = origin[2];
	rt_light_volume_locals[slot].half_extents[0] = half_extents[0];
	rt_light_volume_locals[slot].half_extents[1] = half_extents[1];
	rt_light_volume_locals[slot].half_extents[2] = half_extents[2];
	rt_light_volume_locals[slot].bounds = max_half * 2.0f;
	return slot;
}

int RT_LightVolumeLocalAdd (const float origin[3], float bounds)
{
	if (!isfinite (bounds) || !(bounds > 0.0f))
	{
		return RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS;
	}

	const float half = bounds * 0.5f;
	const float half_extents[3] = { half, half, half };
	return RT_LightVolumeLocalAddBox (origin, half_extents);
}

void RT_LightVolumeLocalReset (void)
{
	rt_light_volume_local_count = 0;
	rt_light_volume_has_saved_block = 0;
	for (int i = 0; i < QR_LIGHT_VOLUME_MAX_LOCAL; i++)
	{
		rt_light_volume_locals[i].origin[0] = 0.0f;
		rt_light_volume_locals[i].origin[1] = 0.0f;
		rt_light_volume_locals[i].origin[2] = 0.0f;
		rt_light_volume_locals[i].bounds = 0.0f;
		rt_light_volume_locals[i].half_extents[0] = 0.0f;
		rt_light_volume_locals[i].half_extents[1] = 0.0f;
		rt_light_volume_locals[i].half_extents[2] = 0.0f;
	}
}

void RT_LightVolumeLocalSetHasSavedBlock (int has_saved_block)
{
	rt_light_volume_has_saved_block = has_saved_block ? 1 : 0;
}

int RT_LightVolumeLocalHasSavedBlock (void)
{
	return rt_light_volume_has_saved_block;
}

int RT_LightVolumeLocalAutoGenerate (const QrLocalLightVolumeGenInfo *gen_info)
{
	if (gen_info == NULL || rt_light_volume_has_saved_block || rt_light_volume_local_count > 0)
	{
		return rt_light_volume_local_count;
	}

	QrLightVolumeLocal generated[QR_LIGHT_VOLUME_MAX_LOCAL] = { { { { 0.0f, 0.0f, 0.0f } }, 0.0f, { { 0.0f, 0.0f, 0.0f } } } };
	uint32_t           generated_count = 0u;

	if (qrGenerateLocalLightVolumes (gen_info, generated, &generated_count) != QR_SUCCESS)
	{
		return 0;
	}

	for (uint32_t i = 0u; i < generated_count && rt_light_volume_local_count < QR_LIGHT_VOLUME_MAX_LOCAL; i++)
	{
		(void)RT_LightVolumeLocalAddBox (generated[i].origin.data, generated[i].halfExtents.data);
	}

	return rt_light_volume_local_count;
}

int RT_LightVolumeLocalCount (void)
{
	return rt_light_volume_local_count;
}

const rt_light_volume_local_t *RT_LightVolumeLocalGet (int index)
{
	if (index < 0 || index >= rt_light_volume_local_count || index >= QR_LIGHT_VOLUME_MAX_LOCAL)
	{
		return NULL;
	}

	return &rt_light_volume_locals[index];
}

void RT_LightVolumeLocalFill (QrDrawFrameIlluminationParams *params)
{
	if (params == NULL)
	{
		return;
	}

	uint32_t local_count = 0u;
	if (rt_light_volume_local_count > 0)
	{
		local_count = (rt_light_volume_local_count < QR_LIGHT_VOLUME_MAX_LOCAL)
		                  ? (uint32_t)rt_light_volume_local_count
		                  : (uint32_t)QR_LIGHT_VOLUME_MAX_LOCAL;
	}

	params->lightVolumeLocalCount = local_count;
	for (uint32_t i = 0u; i < local_count; i++)
	{
		params->lightVolumeLocal[i].origin.data[0] = rt_light_volume_locals[i].origin[0];
		params->lightVolumeLocal[i].origin.data[1] = rt_light_volume_locals[i].origin[1];
		params->lightVolumeLocal[i].origin.data[2] = rt_light_volume_locals[i].origin[2];
		params->lightVolumeLocal[i].bounds = rt_light_volume_locals[i].bounds;
		params->lightVolumeLocal[i].halfExtents.data[0] = rt_light_volume_locals[i].half_extents[0];
		params->lightVolumeLocal[i].halfExtents.data[1] = rt_light_volume_locals[i].half_extents[1];
		params->lightVolumeLocal[i].halfExtents.data[2] = rt_light_volume_locals[i].half_extents[2];
	}
}
