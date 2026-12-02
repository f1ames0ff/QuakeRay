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

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RT_LIGHT_REGISTRY_CAPACITY 4095

#define RT_LIGHT_RENDERER_KEEP_SUM 0.0001f
#define RT_LIGHT_KEEP_SUM          0.0002f
/* Spherical and spot lights pass through QuakeRelativePowerToMeters (/ 1600.0f) in
   qr_spatial_adapter.cpp before LightManager checks kLightMinColorSum (0.0001f). */
#define RT_LIGHT_KEEP_POINT_SUM    (RT_LIGHT_KEEP_SUM * 1600.0f)

typedef struct rt_light_budget_s
{
	int used;
} rt_light_budget_t;

void RT_LightBudgetInit (rt_light_budget_t *budget);
int  RT_LightBudgetRemaining (const rt_light_budget_t *budget);
int  RT_LightBudgetClaim (rt_light_budget_t *budget, int count);
void RT_LightBudgetRefund (rt_light_budget_t *budget, int count);

void RT_KeepEmissiveLightColor (float color[3]);
void RT_KeepPointLightColor (float color[3]);

#ifdef __cplusplus
}
#endif
