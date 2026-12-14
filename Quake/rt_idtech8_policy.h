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

/* Pure policy helpers of the id Tech 8 lighting stack. They hold no engine state so the host
   test suite (rt_idtech8_policy_tests) can pin them without the renderer. */

/* rt_gi_level drives the legacy traced indirect pass (Q2RTX pt_num_bounce_rays). It is bypassed
   entirely while the id Tech 8 final gather is on. */
int RT_LegacyGiLevelActive (int final_gather_enabled);

/* rt_final_gather_quality: 0 = (1/2)x(1/2) gather, 1 = (1/4)x(1/4) gather. */
#define RT_FINAL_GATHER_QUALITY_MAX 1

/* Next rt_final_gather_quality after a menu step in direction dir (wraps). */
int RT_StepFinalGatherQuality (int current, int dir);

#ifdef __cplusplus
}
#endif
