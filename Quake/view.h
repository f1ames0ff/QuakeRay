/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2010-2014 QuakeSpasm developers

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

#ifndef _QUAKE_VIEW_H
#define _QUAKE_VIEW_H

extern cvar_t vid_gamma;
extern cvar_t vid_contrast;

extern uint8_t v_blend[4];

extern float rt_ef_damage_pulse;
extern float rt_ef_damage_peak;
extern float rt_ef_damage_elapsed;
extern float rt_ef_lowhealth_pulse;
extern float rt_ef_liquid_pulse;
extern float rt_ef_pickup_pulse;
extern float rt_ef_suit_pulse;
extern float    rt_waterdrops_wetness;
extern float    rt_waterdrops_elapsed;
extern qboolean rt_waterdrops_is_slime;
extern int      rt_waterdrops_prev_media;

void  RT_TriggerWaterDrops (qboolean is_slime);
void  V_ResetRtEffects (void);
void  V_Init (void);
void  V_RenderView (task_handle_t begin_rendering_task, task_handle_t setup_frame_task, task_handle_t draw_done_task);
void  V_CalcBlend (void);
void  V_SetupFrame (void);
float V_CalcRoll (vec3_t angles, vec3_t velocity);
void  V_RestoreAngles (void);
// void V_UpdatePalette (void); //johnfitz

#endif /* _QUAKE_VIEW_H */
