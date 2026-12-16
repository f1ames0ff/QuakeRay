/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
*/

#ifndef RT_WEAPONS_H
#define RT_WEAPONS_H

#include "q_stdinc.h"
#include "../shared/rt_viewmodel_math.h"

struct qmodel_s;

void             RT_WEAPONS_Init (void);
void             RT_WEAPONS_Shutdown (void);
void             RT_WEAPONS_Reload (void);
int              RT_WEAPONS_ModelVariant (const struct qmodel_s *model);
rt_weapon_pose_t RT_WEAPONS_GetPose (const char *model_name, int pos_mode, int variant);
qboolean         RT_WEAPONS_HasExplicitPose (const char *model_name, int pos_mode, int variant);

int              RT_WEAPONS_EntryCount (void);
const char      *RT_WEAPONS_EntryName (int index);
qboolean         RT_WEAPONS_SetPose (const char *name, int pos_mode, int variant, const rt_weapon_pose_t *pose);
qboolean         RT_WEAPONS_ResetPose (const char *name, int pos_mode, int variant);
qboolean         RT_WEAPONS_CopyPose (const char *name, int dst_mode, int dst_variant, int src_mode, int src_variant);
qboolean         RT_WEAPONS_SaveFile (char *out_path, size_t out_path_size);

#endif /* RT_WEAPONS_H */
