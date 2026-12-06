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

#include "rt_idtech8_policy.h"

int RT_LegacyGiLevelActive (int final_gather_enabled)
{
	return final_gather_enabled ? 0 : 1;
}

int RT_StepFinalGatherQuality (int current, int dir)
{
	const int count = RT_FINAL_GATHER_QUALITY_MAX + 1;
	int		  next = current < 0 ? 0 : (current > RT_FINAL_GATHER_QUALITY_MAX ? RT_FINAL_GATHER_QUALITY_MAX : current);

	next += dir < 0 ? -1 : 1;
	return ((next % count) + count) % count;
}
