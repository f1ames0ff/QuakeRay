/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
*/

// rt_wpn_calib.h -- temporary devmode ImGui calibrator for per-weapon viewmodel tuning.

#ifndef RT_WPN_CALIB_H
#define RT_WPN_CALIB_H

#include "quakedef.h"

void     RT_WpnCalib_Register (void);
void     RT_WpnCalib_Unregister (void);
qboolean RT_WpnCalib_Active (void);
qboolean RT_WpnCalib_CursorActive (void);
void     RT_WpnCalib_Close (void);
void     RT_WpnCalib_DrainActions (void);
void     RT_WpnCalib_DrawGui (int viewport_w, int viewport_h);
qboolean RT_WpnCalib_GuiProcessEvent (const void *sdl_event);

#endif /* RT_WPN_CALIB_H */
