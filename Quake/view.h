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

#define RT_SCREEN_LIQUID_DMG_NONE        0
#define RT_SCREEN_LIQUID_DMG_BLOOD       1
#define RT_SCREEN_LIQUID_DMG_BLOOD_MELEE 2
#define RT_SCREEN_LIQUID_DMG_ACID        3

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

void     RT_TriggerWaterDrops (qboolean is_slime);
void     RT_SplashBloodDrops (int count, float size_scale);
void     RT_SplashBloodDropsPaced (int count, float size_scale, float cooldown_sec);
void     RT_SplashAcidDrops (int count);
void     RT_SplashAcidDropsPaced (int count, float cooldown_sec);
void     RT_TrackAcidProjectile (const vec3_t pos);
qboolean RT_ScreenLiquids_IsAcidSuppressingBlood (void);
qboolean RT_IsPlayerSelfBloodOrigin (const float org[3]);
void     RT_TriggerDeathBloodDrops (void);
float    RT_ScreenLiquids_ProximityStrength (float dist, float max_dist, float min_strength, float max_strength);
void     RT_NotifyLocalPlayerDamage (int kind, float damage);
void     V_ResetRtEffects (void);
void  V_Init (void);
void  V_RenderView (task_handle_t begin_rendering_task, task_handle_t setup_frame_task, task_handle_t draw_done_task);
void  V_CalcBlend (void);
void  V_SetupFrame (void);
float V_CalcRoll (vec3_t angles, vec3_t velocity);
void  V_RestoreAngles (void);
// void V_UpdatePalette (void); //johnfitz

#endif /* _QUAKE_VIEW_H */
