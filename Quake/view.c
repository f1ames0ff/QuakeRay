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
// view.c -- player eye positioning

#include "quakedef.h"
#include "photocam.h"
#include "observer.h"

/*

The view is allowed to move slightly from it's true position for bobbing,
but if it exceeds 8 pixels linear distance (spherical, not box), the list of
entities sent from the server may not include everything in the pvs, especially
when crossing a water boudnary.

*/

cvar_t scr_ofsx = {"scr_ofsx", "0", CVAR_NONE};
cvar_t scr_ofsy = {"scr_ofsy", "0", CVAR_NONE};
cvar_t scr_ofsz = {"scr_ofsz", "0", CVAR_NONE};

cvar_t cl_rollspeed = {"cl_rollspeed", "200", CVAR_NONE};
cvar_t cl_rollangle = {"cl_rollangle", "2.0", CVAR_ARCHIVE};

cvar_t cl_bob = {"cl_bob", "0.02", CVAR_ARCHIVE};
cvar_t cl_bobcycle = {"cl_bobcycle", "0.6", CVAR_NONE};
cvar_t cl_bobup = {"cl_bobup", "0.5", CVAR_NONE};

cvar_t v_kicktime = {"v_kicktime", "0.5", CVAR_NONE};
cvar_t v_kickroll = {"v_kickroll", "0.6", CVAR_NONE};
cvar_t v_kickpitch = {"v_kickpitch", "0.6", CVAR_NONE};
cvar_t v_gunkick = {"v_gunkick", "1", CVAR_ARCHIVE}; // johnfitz

cvar_t v_iyaw_cycle = {"v_iyaw_cycle", "2", CVAR_NONE};
cvar_t v_iroll_cycle = {"v_iroll_cycle", "0.5", CVAR_NONE};
cvar_t v_ipitch_cycle = {"v_ipitch_cycle", "1", CVAR_NONE};
cvar_t v_iyaw_level = {"v_iyaw_level", "0.3", CVAR_NONE};
cvar_t v_iroll_level = {"v_iroll_level", "0.1", CVAR_NONE};
cvar_t v_ipitch_level = {"v_ipitch_level", "0.3", CVAR_NONE};

cvar_t v_idlescale = {"v_idlescale", "0", CVAR_NONE};

cvar_t crosshair = {"crosshair", "1", CVAR_ARCHIVE};
cvar_t crosshair_def = {"crosshair_def", "0", CVAR_ARCHIVE};
cvar_t crosshair_size = {"crosshair_size", "20", CVAR_ARCHIVE};
cvar_t crosshair_color = {"crosshair_color", "0", CVAR_ARCHIVE};
cvar_t crosshair_alpha = {"crosshair_alpha", "1", CVAR_ARCHIVE};

cvar_t gl_cshiftpercent = {"gl_cshiftpercent", "100", CVAR_NONE};
cvar_t gl_cshiftpercent_contents = {"gl_cshiftpercent_contents", "100", CVAR_NONE}; // QuakeSpasm
cvar_t gl_cshiftpercent_damage = {"gl_cshiftpercent_damage", "100", CVAR_NONE};     // QuakeSpasm
cvar_t gl_cshiftpercent_bonus = {"gl_cshiftpercent_bonus", "100", CVAR_NONE};       // QuakeSpasm
cvar_t gl_cshiftpercent_powerup = {"gl_cshiftpercent_powerup", "100", CVAR_NONE};   // QuakeSpasm

cvar_t r_viewmodel_quake = {"r_viewmodel_quake", "1", CVAR_ARCHIVE};

float v_dmg_time, v_dmg_roll, v_dmg_pitch;
qboolean rt_dmg_inthisframe;
extern cvar_t rt_blooddrops;
extern cvar_t rt_aciddrops;

float rt_ef_damage_pulse;
float rt_ef_damage_peak;
float rt_ef_damage_elapsed;
float rt_ef_lowhealth_pulse;
float rt_ef_liquid_pulse;
float rt_ef_pickup_pulse;
float rt_ef_suit_pulse;
static int rt_ef_prev_health = 0;

static qboolean rt_sv_dmg_valid = false;
static int      rt_sv_dmg_kind = RT_SCREEN_LIQUID_DMG_NONE;
static float    rt_sv_dmg_amount = 0.0f;
static double   rt_sv_dmg_time = -10.0;

static qboolean rt_acid_proj_valid = false;
static vec3_t   rt_acid_proj_pos;
static double   rt_acid_proj_time = -10.0;

void V_ResetRtEffects (void)
{
	rt_ef_damage_pulse = 0.0f;
	rt_ef_damage_peak = 0.0f;
	rt_ef_damage_elapsed = 0.0f;
	rt_ef_lowhealth_pulse = 0.0f;
	rt_ef_liquid_pulse = 0.0f;
	rt_ef_pickup_pulse = 0.0f;
	rt_ef_suit_pulse = 0.0f;
	if (vulkan_globals.instance != NULL)
		qrResetScreenLiquids (vulkan_globals.instance);
	rt_sv_dmg_valid = false;
	rt_sv_dmg_kind = RT_SCREEN_LIQUID_DMG_NONE;
	rt_sv_dmg_amount = 0.0f;
	rt_sv_dmg_time = -10.0;
	rt_acid_proj_valid = false;
	rt_acid_proj_time = -10.0;
	rt_ef_prev_health = 0;
	rt_dmg_inthisframe = false;
}

void RT_TriggerWaterDrops (qboolean is_slime)
{
	if (vulkan_globals.instance == NULL)
		return;
	qrTriggerScreenLiquidEmerge (
		vulkan_globals.instance,
		is_slime ? QR_SCREEN_LIQUID_EMERGE_ACID : QR_SCREEN_LIQUID_EMERGE_WATER);
}

void RT_SplashBloodDrops (int count, float size_scale)
{
	RT_SplashBloodDropsPaced (count, size_scale, 0.0f);
}

void RT_SplashBloodDropsPaced (int count, float size_scale, float cooldown_sec)
{
	if (!CVAR_TO_BOOL (rt_blooddrops) || count <= 0 || vulkan_globals.instance == NULL)
		return;
	const QrScreenLiquidSplashInfo splash = {
		.kind = QR_SCREEN_LIQUID_DROP_BLOOD,
		.count = (uint32_t)count,
		.sizeScale = size_scale,
		.cooldownSec = cooldown_sec,
		.flags = 0u,
	};
	qrAddScreenLiquidSplash (vulkan_globals.instance, &splash);
}

void RT_SplashAcidDrops (int count)
{
	RT_SplashAcidDropsPaced (count, 0.0f);
}

void RT_SplashAcidDropsPaced (int count, float cooldown_sec)
{
	if (!CVAR_TO_BOOL (rt_aciddrops) || count <= 0 || vulkan_globals.instance == NULL)
		return;
	const QrScreenLiquidSplashInfo splash = {
		.kind = QR_SCREEN_LIQUID_DROP_ACID,
		.count = (uint32_t)count,
		.sizeScale = 1.0f,
		.cooldownSec = cooldown_sec,
		.flags = 0u,
	};
	qrAddScreenLiquidSplash (vulkan_globals.instance, &splash);
}

void RT_TrackAcidProjectile (const vec3_t pos)
{
	VectorCopy (pos, rt_acid_proj_pos);
	rt_acid_proj_time = cl.time;
	rt_acid_proj_valid = true;
}

qboolean RT_ScreenLiquids_IsAcidSuppressingBlood (void)
{
	QrScreenLiquidsStatus status = {0};
	if (vulkan_globals.instance == NULL ||
	    qrGetScreenLiquidsStatus (vulkan_globals.instance, &status) != QR_SUCCESS)
	{
		return false;
	}
	return status.acidSuppressingBlood != 0;
}

float RT_ScreenLiquids_ProximityStrength (
	float dist, float max_dist, float min_strength, float max_strength)
{
	float t;
	if (!isfinite (dist) || !isfinite (max_dist) || max_dist <= 1e-4f || dist < 0.0f || dist >= max_dist)
		return 0.0f;
	t = CLAMP (0.0f, 1.0f - CLAMP (0.0f, dist / max_dist, 1.0f), 1.0f);
	return CLAMP (0.0f, min_strength + (max_strength - min_strength) * (t * (2.0f - t)), 1.0f);
}

static qboolean RT_IsWithinBloodBox (
	float dx, float dy, float dz, float xy_lim, float z_min, float z_max)
{
	return dx <= xy_lim && dy <= xy_lim && dz >= z_min && dz <= z_max;
}

static float RT_FindNearestOtherAliasDistSq (const float org[3])
{
	float best_other_dist_sq = 1e30f;

	for (int i = 1; i < cl.num_entities; ++i)
	{
		const entity_t *ent = &cl.entities[i];
		float           ex, ey, ez, d2;
		if (i == cl.viewentity || ent->model == NULL || ent->model->type != mod_alias ||
		    ent->msgtime != cl.mtime[0])
			continue;
		ex = org[0] - ent->origin[0];
		ey = org[1] - ent->origin[1];
		ez = org[2] - (ent->origin[2] + 8.0f);
		d2 = ex * ex + ey * ey + ez * ez;
		if (d2 < best_other_dist_sq)
			best_other_dist_sq = d2;
	}

	return best_other_dist_sq;
}

qboolean RT_IsPlayerSelfBloodOrigin (const float org[3])
{
	const float *porg;
	float        dx, dy, dz;
	float        player_dist_sq;
	float        best_other_dist_sq;

	if (org == NULL || cls.signon != SIGNONS || cl.entities == NULL ||
	    cl.viewentity <= 0 || cl.viewentity >= cl.num_entities)
		return false;

	porg = cl.entities[cl.viewentity].origin;
	dx = fabsf (org[0] - porg[0]);
	dy = fabsf (org[1] - porg[1]);
	dz = org[2] - porg[2];

	if (RT_IsWithinBloodBox (dx, dy, dz, 18.0f, -26.0f, 36.0f))
		return true;

	if (!RT_IsWithinBloodBox (dx, dy, dz, 26.0f, -30.0f, 42.0f))
		return false;

	player_dist_sq = (org[0] - porg[0]) * (org[0] - porg[0]) +
	                 (org[1] - porg[1]) * (org[1] - porg[1]) +
	                 (org[2] - (porg[2] + 8.0f)) * (org[2] - (porg[2] + 8.0f));
	best_other_dist_sq = RT_FindNearestOtherAliasDistSq (org);

	return (player_dist_sq <= best_other_dist_sq + 64.0f);
}

void RT_TriggerDeathBloodDrops (void)
{
	if (!CVAR_TO_BOOL (rt_blooddrops) || vulkan_globals.instance == NULL)
		return;
	const QrScreenLiquidSplashInfo splash = {
		.kind = QR_SCREEN_LIQUID_DROP_BLOOD,
		.count = 3u,
		.sizeScale = 0.92f,
		.cooldownSec = 0.0f,
		.flags = QR_SCREEN_LIQUID_SPLASH_ENSURE_MIN_COUNT_BIT | QR_SCREEN_LIQUID_SPLASH_SNAP_GRAVITY_BIT,
	};
	qrAddScreenLiquidSplash (vulkan_globals.instance, &splash);
}

void RT_NotifyLocalPlayerDamage (int kind, float damage)
{
	rt_sv_dmg_valid = true;
	rt_sv_dmg_kind = kind;
	rt_sv_dmg_amount = damage;
	rt_sv_dmg_time = cl.time;
}

extern int in_forward, in_forward2, in_back;

vec3_t v_punchangles[2];       // johnfitz -- copied from cl.punchangle.  0 is current, 1 is previous value. never the same unless map just loaded
double v_punchangles_times[2]; // spike -- times, to avoid assumptions...

extern qboolean needs_relink;

extern cvar_t rt_hud_minimal;
extern cvar_t rt_viewm_scale; // matches the transform of the rendered viewmodel

/*
===============
V_CalcRoll

Used by view and sv_user
===============
*/
float V_CalcRoll (vec3_t angles, vec3_t velocity)
{
	vec3_t forward, right, up;

	AngleVectors (angles, forward, right, up);
	float side = DotProduct(velocity, right);
	float sign = side < 0 ? -1 : 1;
	side = fabsf (side);

	float value = cl_rollangle.value;
	//	if (cl.inwater)
	//		value *= 6;

	if (side < cl_rollspeed.value)
		side = side * value / cl_rollspeed.value;
	else
		side = value;

	return side * sign;
}

/*
===============
V_CalcBob

===============
*/
float V_CalcBob (void)
{
	if (!cl_bobcycle.value) /* Avoid divide-by-zero, don't bob */
		return 0.0f;

	float cycle = cl.time - (int)(cl.time / cl_bobcycle.value) * cl_bobcycle.value;
	cycle /= cl_bobcycle.value;
	if (cycle < cl_bobup.value)
		cycle = M_PI * cycle / cl_bobup.value;
	else
		cycle = M_PI + M_PI * (cycle - cl_bobup.value) / (1.0 - cl_bobup.value);

	// bob is proportional to velocity in the xy plane
	// (don't count Z, or jumping messes it up)

	float bob = sqrt(cl.velocity[0] * cl.velocity[0] + cl.velocity[1] * cl.velocity[1]) * cl_bob.value;
	// Con_Printf ("speed: %5.1f\n", VectorLength(cl.velocity));
	bob = bob * 0.3f + bob * 0.7f * sinf (cycle);
	if (bob > 4)
		bob = 4;
	else if (bob < -7)
		bob = -7;
	return bob;
}

//=============================================================================

cvar_t v_centermove = {"v_centermove", "0.15", CVAR_NONE};
cvar_t v_centerspeed = {"v_centerspeed", "500", CVAR_NONE};

void V_StartPitchDrift (void)
{
#if 1
	if (cl.laststop == cl.time)
	{
		return; // something else is keeping it from drifting
	}
#endif
	if (cl.nodrift || !cl.pitchvel)
	{
		cl.pitchvel = v_centerspeed.value;
		cl.nodrift = false;
		cl.driftmove = 0;
	}
}

void V_StopPitchDrift (void)
{
	cl.laststop = cl.time;
	cl.nodrift = true;
	cl.pitchvel = 0;
}

/*
===============
V_DriftPitch

Moves the client pitch angle towards cl.idealpitch sent by the server.

If the user is adjusting pitch manually, either with lookup/lookdown,
mlook and mouse, or klook and keyboard, pitch drifting is constantly stopped.

Drifting is enabled when the center view key is hit, mlook is released and
lookspring is non 0, or when
===============
*/
void V_DriftPitch (void)
{
	if (noclip_anglehack || !cl.onground || cls.demoplayback)
	// FIXME: noclip_anglehack is set on the server, so in a nonlocal game this won't work.
	{
		cl.driftmove = 0;
		cl.pitchvel = 0;
		return;
	}

	// don't count small mouse motion
	if (cl.nodrift)
	{
		if (fabs (cl.movecmds[(cl.movemessages - 1) & MOVECMDS_MASK].forwardmove) < cl_forwardspeed.value)
			cl.driftmove = 0;
		else
			cl.driftmove += host_frametime;

		if (cl.driftmove > v_centermove.value)
		{
			if (lookspring.value)
				V_StartPitchDrift ();
		}
		return;
	}

	float delta = cl.statsf[STAT_IDEALPITCH] - cl.viewangles[PITCH];

	if (!delta)
	{
		cl.pitchvel = 0;
		return;
	}

	float move = host_frametime * cl.pitchvel;
	cl.pitchvel += host_frametime * v_centerspeed.value;

	// Con_Printf ("move: %f (%f)\n", move, host_frametime);

	if (delta > 0)
	{
		if (move > delta)
		{
			cl.pitchvel = 0;
			move = delta;
		}
		cl.viewangles[PITCH] += move;
	}
	else if (delta < 0)
	{
		if (move > -delta)
		{
			cl.pitchvel = 0;
			move = -delta;
		}
		cl.viewangles[PITCH] -= move;
	}
}

/*
==============================================================================

    VIEW BLENDING

==============================================================================
*/

cshift_t cshift_empty = {{130, 80, 50}, 0};
cshift_t cshift_water = {{130, 80, 50}, 128};
cshift_t cshift_slime = {{0, 25, 5}, 150};
cshift_t cshift_lava = {{255, 80, 0}, 150};

uint8_t v_blend[4]; // rgba 0 - 255

// johnfitz -- deleted BuildGammaTable(), V_CheckGamma(), gammatable[], and ramps[][]

static qboolean V_IsRecentAcidProjectileHit (const vec3_t raw_from, const vec3_t player_org)
{
	vec3_t acid_delta;
	float  d_from, d_player;

	if (!rt_acid_proj_valid || fabs (cl.time - rt_acid_proj_time) > 0.25)
		return false;

	VectorSubtract (raw_from, rt_acid_proj_pos, acid_delta);
	d_from = VectorLength (acid_delta);
	VectorSubtract (player_org, rt_acid_proj_pos, acid_delta);
	d_player = VectorLength (acid_delta);
	return d_from < 96.0f || d_player < 160.0f;
}

static void V_TriggerDamageScreenLiquids (
	const vec3_t raw_from, const entity_t *ent, int blood, int armor)
{
	const int      contents = (cl.worldmodel != NULL)
	                              ? Mod_PointInLeaf (r_refdef.vieworg, cl.worldmodel)->contents
	                              : CONTENTS_EMPTY;
	const qboolean submerged = (contents == CONTENTS_WATER || contents == CONTENTS_SLIME || contents == CONTENTS_LAVA);

	if (rt_sv_dmg_valid && fabs (cl.time - rt_sv_dmg_time) <= 0.15)
	{
		const int   kind = rt_sv_dmg_kind;
		const float sv_amt = rt_sv_dmg_amount;
		rt_sv_dmg_valid = false;
		if (!submerged && kind == RT_SCREEN_LIQUID_DMG_ACID && (blood > 0 || armor > 0 || sv_amt > 0.0f))
			RT_SplashAcidDropsPaced (1, 0.25f);
		return;
	}

	if (!submerged && V_IsRecentAcidProjectileHit (raw_from, ent->origin))
		RT_SplashAcidDropsPaced (1, 0.25f);
}

/*
===============
V_ParseDamage
===============
*/
void V_ParseDamage (void)
{
	vec3_t    from;
	vec3_t    forward, right, up;

	int armor = MSG_ReadByte();
	int blood = MSG_ReadByte();
	for (int i = 0; i < 3; i++)
		from[i] = MSG_ReadCoord (cl.protocolflags);

	float count = blood * 0.5 + armor * 0.5;
	if (count < 10)
		count = 10;

	const float damage_amount = CLAMP (0.0f, count / 40.0f, 1.0f);
	if (damage_amount > rt_ef_damage_pulse)
	{
		rt_ef_damage_pulse = damage_amount;
		rt_ef_damage_peak = damage_amount;
		rt_ef_damage_elapsed = 0.0f;
	}

	cl.faceanimtime = cl.time + 0.2; // but sbar face into pain frame

	cl.cshifts[CSHIFT_DAMAGE].percent += 3 * count;
	if (cl.cshifts[CSHIFT_DAMAGE].percent < 0)
		cl.cshifts[CSHIFT_DAMAGE].percent = 0;
	if (cl.cshifts[CSHIFT_DAMAGE].percent > 150)
		cl.cshifts[CSHIFT_DAMAGE].percent = 150;

	if (armor > blood)
	{
		cl.cshifts[CSHIFT_DAMAGE].destcolor[0] = 200;
		cl.cshifts[CSHIFT_DAMAGE].destcolor[1] = 100;
		cl.cshifts[CSHIFT_DAMAGE].destcolor[2] = 100;
	}
	else if (armor)
	{
		cl.cshifts[CSHIFT_DAMAGE].destcolor[0] = 220;
		cl.cshifts[CSHIFT_DAMAGE].destcolor[1] = 50;
		cl.cshifts[CSHIFT_DAMAGE].destcolor[2] = 50;
	}
	else
	{
		cl.cshifts[CSHIFT_DAMAGE].destcolor[0] = 255;
		cl.cshifts[CSHIFT_DAMAGE].destcolor[1] = 0;
		cl.cshifts[CSHIFT_DAMAGE].destcolor[2] = 0;
	}

	//
	// calculate view angle kicks and screen liquid splashes
	//
	entity_t *ent = &cl.entities[cl.viewentity];
	vec3_t    raw_from;
	VectorCopy (from, raw_from);

	VectorSubtract (from, ent->origin, from);
	VectorNormalize (from);

	V_TriggerDamageScreenLiquids (raw_from, ent, blood, armor);

	AngleVectors (ent->angles, forward, right, up);

	float side = DotProduct(from, right);
	v_dmg_roll = count * side * v_kickroll.value;

	side = DotProduct (from, forward);
	v_dmg_pitch = count * side * v_kickpitch.value;

	v_dmg_time = v_kicktime.value;

	rt_dmg_inthisframe = true;
}

/*
==================
V_cshift_f
==================
*/
void V_cshift_f (void)
{
	cshift_empty.destcolor[0] = atoi (Cmd_Argv (1));
	cshift_empty.destcolor[1] = atoi (Cmd_Argv (2));
	cshift_empty.destcolor[2] = atoi (Cmd_Argv (3));
	cshift_empty.percent = atoi (Cmd_Argv (4));
}

/*
==================
V_BonusFlash_f

When you run over an item, the server sends this command
==================
*/
void V_BonusFlash_f (void)
{
	cl.cshifts[CSHIFT_BONUS].destcolor[0] = 215;
	cl.cshifts[CSHIFT_BONUS].destcolor[1] = 186;
	cl.cshifts[CSHIFT_BONUS].destcolor[2] = 69;
	cl.cshifts[CSHIFT_BONUS].percent = 50;
	rt_ef_pickup_pulse = 1.0f;
}

/*
=============
V_SetContentsColor

Underwater, lava, etc each has a color shift
=============
*/
void V_SetContentsColor (int contents)
{
	switch (contents)
	{
	case CONTENTS_EMPTY:
	case CONTENTS_SOLID:
	case CONTENTS_SKY: // johnfitz -- no blend in sky
		cl.cshifts[CSHIFT_CONTENTS] = cshift_empty;
		break;
	case CONTENTS_LAVA:
		cl.cshifts[CSHIFT_CONTENTS] = cshift_lava;
		break;
	case CONTENTS_SLIME:
		cl.cshifts[CSHIFT_CONTENTS] = cshift_slime;
		break;
	default:
		cl.cshifts[CSHIFT_CONTENTS] = cshift_water;
	}
}

/*
=============
V_CalcPowerupCshift
=============
*/
void V_CalcPowerupCshift (void)
{
	if (cl.items & IT_QUAD)
	{
		cl.cshifts[CSHIFT_POWERUP].destcolor[0] = 0;
		cl.cshifts[CSHIFT_POWERUP].destcolor[1] = 0;
		cl.cshifts[CSHIFT_POWERUP].destcolor[2] = 255;
		cl.cshifts[CSHIFT_POWERUP].percent = 30;
	}
    else if (cl.items & IT_SUIT)
	{
		cl.cshifts[CSHIFT_POWERUP].destcolor[0] = 0;
		cl.cshifts[CSHIFT_POWERUP].destcolor[1] = 255;
		cl.cshifts[CSHIFT_POWERUP].destcolor[2] = 0;
		cl.cshifts[CSHIFT_POWERUP].percent = 20;
	}
	else if (cl.items & IT_INVISIBILITY)
	{
		cl.cshifts[CSHIFT_POWERUP].destcolor[0] = 100;
		cl.cshifts[CSHIFT_POWERUP].destcolor[1] = 100;
		cl.cshifts[CSHIFT_POWERUP].destcolor[2] = 100;
		cl.cshifts[CSHIFT_POWERUP].percent = 100;
	}
	else if (cl.items & IT_INVULNERABILITY)
	{
		cl.cshifts[CSHIFT_POWERUP].destcolor[0] = 255;
		cl.cshifts[CSHIFT_POWERUP].destcolor[1] = 255;
		cl.cshifts[CSHIFT_POWERUP].destcolor[2] = 0;
		cl.cshifts[CSHIFT_POWERUP].percent = 30;
	}
	else
		cl.cshifts[CSHIFT_POWERUP].percent = 0;
}

/*
=============
V_CalcBlend
=============
*/
void V_CalcBlend (void)
{
	cvar_t *cshiftpercent_cvars[NUM_CSHIFTS] = {&gl_cshiftpercent_contents, &gl_cshiftpercent_damage, &gl_cshiftpercent_bonus, &gl_cshiftpercent_powerup};

	float r = 0;
	float g = 0;
	float b = 0;
	float a = 0;

	for (int j = 0; j < NUM_CSHIFTS; j++)
	{
		if (!gl_cshiftpercent.value)
			continue;

		// johnfitz -- only apply leaf contents color shifts during intermission
		if (cl.intermission && j != CSHIFT_CONTENTS)
			continue;
		// johnfitz

		float a2 = ((cl.cshifts[j].percent * gl_cshiftpercent.value) / 100.0) / 255.0;
		// QuakeSpasm -- also scale by the specific gl_cshiftpercent_* cvar
		a2 *= (cshiftpercent_cvars[j]->value / 100.0);
		// QuakeSpasm
		if (!a2)
			continue;
		a = a + a2 * (1 - a);
		a2 = a2 / a;
		r = r * (1 - a2) + cl.cshifts[j].destcolor[0] * a2;
		g = g * (1 - a2) + cl.cshifts[j].destcolor[1] * a2;
		b = b * (1 - a2) + cl.cshifts[j].destcolor[2] * a2;
	}

	v_blend[0] = CLAMP (0.0f, r, 255.0f);
	v_blend[1] = CLAMP (0.0f, g, 255.0f);
	v_blend[2] = CLAMP (0.0f, b, 255.0f);
	v_blend[3] = CLAMP (0.0f, a * 255.0f, 255.0f);
}

static void V_StepPulse (float *value, float target, float up_time, float down_time)
{
	const float rate = (target > *value) ? up_time : down_time;
	*value += (target - *value) * (float)CLAMP (0.0, host_frametime / (double)rate, 1.0);
	if (target <= 0.0f && *value < 1e-4f)
		*value = 0.0f;
}

static void V_UpdateRtEffectPulses (void)
{
	if (rt_ef_prev_health <= 0 && cl.stats[STAT_HEALTH] > 0)
	{
		rt_ef_damage_pulse = 0.0f;
		rt_ef_damage_peak = 0.0f;
		rt_ef_damage_elapsed = 0.0f;
		rt_ef_lowhealth_pulse = 0.0f;
		rt_ef_liquid_pulse = 0.0f;
		rt_ef_suit_pulse = 0.0f;
		if (vulkan_globals.instance != NULL)
			qrResetScreenLiquids (vulkan_globals.instance);
		rt_sv_dmg_valid = false;
	}
	rt_ef_prev_health = cl.stats[STAT_HEALTH];

	if (rt_ef_damage_peak > 0.0f)
	{
		const float t = CLAMP (0.0f, rt_ef_damage_elapsed / 0.25f, 1.0f);
		rt_ef_damage_pulse = rt_ef_damage_peak * (1.0f - t) * (1.0f - t);

		if (t >= 1.0f)
		{
			rt_ef_damage_pulse = 0.0f;
			rt_ef_damage_peak = 0.0f;
			rt_ef_damage_elapsed = 0.0f;
		}

		rt_ef_damage_elapsed += (float)host_frametime;
	}

	const float lowhealth_target = (cl.stats[STAT_HEALTH] > 0 && cl.stats[STAT_HEALTH] < 25) ? 0.5f : 0.0f;
	V_StepPulse (&rt_ef_lowhealth_pulse, lowhealth_target, 0.4f, 0.8f);

	rt_ef_pickup_pulse -= (float)(host_frametime * 2.1);
	if (rt_ef_pickup_pulse <= 0)
		rt_ef_pickup_pulse = 0;

	const float suit_target = (cl.items & IT_SUIT) ? 1.0f : 0.0f;
	V_StepPulse (&rt_ef_suit_pulse, suit_target, 1.0f, 0.5f);
}

/*
=============
V_UpdateBlend -- johnfitz -- V_UpdatePalette cleaned up and renamed
=============
*/
static void V_UpdateBlend (void)
{
	V_CalcPowerupCshift ();

	qboolean blend_changed = false;

	for (int i = 0; i < NUM_CSHIFTS; i++)
	{
		if (cl.cshifts[i].percent != cl.prev_cshifts[i].percent)
		{
			blend_changed = true;
			cl.prev_cshifts[i].percent = cl.cshifts[i].percent;
		}
		for (int j = 0; j < 3; j++)
			if (cl.cshifts[i].destcolor[j] != cl.prev_cshifts[i].destcolor[j])
			{
				blend_changed = true;
				cl.prev_cshifts[i].destcolor[j] = cl.cshifts[i].destcolor[j];
			}
	}

	// drop the damage value
	cl.cshifts[CSHIFT_DAMAGE].percent -= host_frametime * 150;
	if (cl.cshifts[CSHIFT_DAMAGE].percent <= 0)
		cl.cshifts[CSHIFT_DAMAGE].percent = 0;

	// drop the bonus value
	cl.cshifts[CSHIFT_BONUS].percent -= host_frametime * 100;
	if (cl.cshifts[CSHIFT_BONUS].percent <= 0)
		cl.cshifts[CSHIFT_BONUS].percent = 0;

	V_UpdateRtEffectPulses ();

	if (blend_changed)
		V_CalcBlend ();
}

/*
==============================================================================

    VIEW RENDERING

==============================================================================
*/

float angledelta (float a)
{
	a = anglemod (a);
	if (a > 180)
		a -= 360;
	return a;
}

/*
==================
CalcGunAngle
==================
*/
void CalcGunAngle (void)
{
	static float oldyaw = 0;
	static float oldpitch = 0;

	float yaw = r_refdef.viewangles[YAW];
	float pitch = -r_refdef.viewangles[PITCH];

	yaw = angledelta (yaw - r_refdef.viewangles[YAW]) * 0.4;
	if (yaw > 10)
		yaw = 10;
	if (yaw < -10)
		yaw = -10;
	pitch = angledelta (-pitch - r_refdef.viewangles[PITCH]) * 0.4;
	if (pitch > 10)
		pitch = 10;
	if (pitch < -10)
		pitch = -10;
	float move = host_frametime * 20;
	if (yaw > oldyaw)
	{
		if (oldyaw + move < yaw)
			yaw = oldyaw + move;
	}
	else
	{
		if (oldyaw - move > yaw)
			yaw = oldyaw - move;
	}

	if (pitch > oldpitch)
	{
		if (oldpitch + move < pitch)
			pitch = oldpitch + move;
	}
	else
	{
		if (oldpitch - move > pitch)
			pitch = oldpitch - move;
	}

	oldyaw = yaw;
	oldpitch = pitch;

	cl.viewent.angles[YAW] = r_refdef.viewangles[YAW] + yaw;
	cl.viewent.angles[PITCH] = -(r_refdef.viewangles[PITCH] + pitch);

	cl.viewent.angles[ROLL] -= v_idlescale.value * sin (cl.time * v_iroll_cycle.value) * v_iroll_level.value;
	cl.viewent.angles[PITCH] -= v_idlescale.value * sin (cl.time * v_ipitch_cycle.value) * v_ipitch_level.value;
	cl.viewent.angles[YAW] -= v_idlescale.value * sin (cl.time * v_iyaw_cycle.value) * v_iyaw_level.value;
}

/*
==============
V_BoundOffsets
==============
*/
void V_BoundOffsets (void)
{
	entity_t* ent = &cl.entities[cl.viewentity];

	// absolutely bound refresh reletive to entity clipping hull
	// so the view can never be inside a solid wall

	if (r_refdef.vieworg[0] < ent->origin[0] - 14)
		r_refdef.vieworg[0] = ent->origin[0] - 14;
	else if (r_refdef.vieworg[0] > ent->origin[0] + 14)
		r_refdef.vieworg[0] = ent->origin[0] + 14;
	if (r_refdef.vieworg[1] < ent->origin[1] - 14)
		r_refdef.vieworg[1] = ent->origin[1] - 14;
	else if (r_refdef.vieworg[1] > ent->origin[1] + 14)
		r_refdef.vieworg[1] = ent->origin[1] + 14;
	if (r_refdef.vieworg[2] < ent->origin[2] - 22)
		r_refdef.vieworg[2] = ent->origin[2] - 22;
	else if (r_refdef.vieworg[2] > ent->origin[2] + 30)
		r_refdef.vieworg[2] = ent->origin[2] + 30;
}

/*
==============
V_AddIdle

Idle swaying
==============
*/
void V_AddIdle (void)
{
	r_refdef.viewangles[ROLL] += v_idlescale.value * sin (cl.time * v_iroll_cycle.value) * v_iroll_level.value;
	r_refdef.viewangles[PITCH] += v_idlescale.value * sin (cl.time * v_ipitch_cycle.value) * v_ipitch_level.value;
	r_refdef.viewangles[YAW] += v_idlescale.value * sin (cl.time * v_iyaw_cycle.value) * v_iyaw_level.value;
}

/*
==============
V_CalcViewRoll

Roll is induced by movement and damage
==============
*/
void V_CalcViewRoll (void)
{
	float side = V_CalcRoll(cl.entities[cl.viewentity].angles, cl.velocity);
	r_refdef.viewangles[ROLL] += side;

	if (v_dmg_time > 0)
	{
		r_refdef.viewangles[ROLL] += v_dmg_time / v_kicktime.value * v_dmg_roll;
		r_refdef.viewangles[PITCH] += v_dmg_time / v_kicktime.value * v_dmg_pitch;
		v_dmg_time -= host_frametime;
	}

	if (cl.stats[STAT_HEALTH] <= 0)
	{
		r_refdef.viewangles[ROLL] = 80; // dead view angle
		return;
	}
}

/*
==================
V_CalcIntermissionRefdef

==================
*/
void V_CalcIntermissionRefdef (void)
{
	// ent is the player model (visible when out of body)
	entity_t* ent = &cl.entities[cl.viewentity];
	// view is the weapon model (only visible from inside body)
	entity_t* view = &cl.viewent;

	VectorCopy (ent->origin, r_refdef.vieworg);
	VectorCopy (ent->angles, r_refdef.viewangles);
	view->model = NULL;
	InvalidateTraceLineCache ();

	// allways idle in intermission
	float old = v_idlescale.value;
	v_idlescale.value = 1;
	V_AddIdle ();
	v_idlescale.value = old;
}

/*
==================
V_CalcRefdef
==================
*/
void V_CalcRefdef (void)
{
	int           i;
	vec3_t        forward, right, up;
	vec3_t        angles;
	static float  oldz = 0;
	static vec3_t punch = {0, 0, 0}; // johnfitz -- v_gunkick
	// johnfitz -- v_gunkick

	V_DriftPitch ();

	// ent is the player model (visible when out of body)
	entity_t* ent = &cl.entities[cl.viewentity];
	// view is the weapon model (only visible from inside body)
	entity_t* view = &cl.viewent;

	// transform the view offset by the model's matrix to get the offset from
	// model origin for the view
	ent->angles[YAW] = cl.viewangles[YAW];      // the model should face the view dir
	ent->angles[PITCH] = -cl.viewangles[PITCH]; // the model should face the view dir

	float bob = V_CalcBob();

	// refresh position
	VectorCopy (ent->origin, r_refdef.vieworg);
	r_refdef.vieworg[2] += cl.stats[STAT_VIEWHEIGHT] + bob;

	// never let it sit exactly on a node line, because a water plane can
	// dissapear when viewed with the eye exactly on it.
	// the server protocol only specifies to 1/16 pixel, so add 1/32 in each axis
	r_refdef.vieworg[0] += 1.0 / 32;
	r_refdef.vieworg[1] += 1.0 / 32;
	r_refdef.vieworg[2] += 1.0 / 32;

	VectorCopy (cl.viewangles, r_refdef.viewangles);
	V_CalcViewRoll ();
	V_AddIdle ();

	// offsets
	angles[PITCH] = -ent->angles[PITCH]; // because entity pitches are actually backward
	angles[YAW] = ent->angles[YAW];
	angles[ROLL] = ent->angles[ROLL];

	AngleVectors (angles, forward, right, up);

	if (cl.maxclients <= 1) // johnfitz -- moved cheat-protection here from V_RenderView
		for (i = 0; i < 3; i++)
			r_refdef.vieworg[i] += scr_ofsx.value * forward[i] + scr_ofsy.value * right[i] + scr_ofsz.value * up[i];

	V_BoundOffsets ();

	// set up gun position
	VectorCopy (cl.viewangles, view->angles);

	CalcGunAngle ();

	VectorCopy (ent->origin, view->origin);
	view->origin[2] += cl.stats[STAT_VIEWHEIGHT];

	for (i = 0; i < 3; i++)
		view->origin[i] += forward[i] * bob * 0.4;
	view->origin[2] += bob;

	if (CVAR_TO_BOOL (r_viewmodel_quake))
	{
		VectorMA (view->origin, 1.5f, vup, view->origin);
		view->origin[2] += 0.5f;

		if (scr_viewsize.value == 110 && !CVAR_TO_BOOL (rt_hud_minimal))
		{
			view->origin[2] += 0.5f;
		}
		else if (scr_viewsize.value == 100)
		{
			view->origin[2] += 1;
		}
	}

	view->model = cl.model_precache[cl.stats[STAT_WEAPON]];
	view->frame = cl.stats[STAT_WEAPONFRAME];
	view->netstate.colormap = 0;

	// johnfitz -- v_gunkick
	if (v_gunkick.value == 1) // original quake kick
		VectorAdd (r_refdef.viewangles, cl.punchangle, r_refdef.viewangles);
	if (v_gunkick.value == 2) // lerped kick
	{
		for (i = 0; i < 3; i++)
			if (punch[i] != v_punchangles[0][i])
			{
				double interval = v_punchangles_times[0] - v_punchangles_times[1];
				if (interval > 0.1)
					interval = 0.1;

				// speed determined by how far we need to lerp in 1/10th of a second
				float delta = (v_punchangles[0][i] - v_punchangles[1][i]) * host_frametime / interval;

				if (delta > 0)
					punch[i] = q_min (punch[i] + delta, v_punchangles[0][i]);
				else if (delta < 0)
					punch[i] = q_max (punch[i] + delta, v_punchangles[0][i]);
			}

		VectorAdd (r_refdef.viewangles, punch, r_refdef.viewangles);
	}
	// johnfitz

	// smooth out stair step ups
	if (!noclip_anglehack && cl.onground && ent->origin[2] - oldz > 0) // johnfitz -- added exception for noclip
	// FIXME: noclip_anglehack is set on the server, so in a nonlocal game this won't work.
	{
		float steptime = cl.time - cl.oldtime;
		if (steptime < 0)
			// FIXME	I_Error ("steptime < 0");
			steptime = 0;

		oldz += steptime * 80;
		if (oldz > ent->origin[2])
			oldz = ent->origin[2];
		if (ent->origin[2] - oldz > 12)
			oldz = ent->origin[2] - 12;
		r_refdef.vieworg[2] += oldz - ent->origin[2];
		view->origin[2] += oldz - ent->origin[2];
	}
	else
		oldz = ent->origin[2];

	// The weapon is drawn smaller by rt_viewm_scale and closer by the same factor:
	// its zero is moved towards the eye, so the two together leave the picture of the
	// weapon as it was while the room it takes in the world shrinks with it. The chase
	// camera reads the origin of the weapon as the eye and draws no weapon, so it is
	// left the eye it takes.
	{
		float viewmscale = CVAR_TO_FLOAT (rt_viewm_scale);

		if (viewmscale > 0.0f && viewmscale != 1.0f && !chase_active.value)
			for (i = 0; i < 3; i++)
				view->origin[i] = r_refdef.vieworg[i] + viewmscale * (view->origin[i] - r_refdef.vieworg[i]);
	}

	if (chase_active.value)
		Chase_UpdateForDrawing (); // johnfitz

	// photocam / camera observer: the free camera takes the
	// view over
	if (PhotoCam_Active ())
		PhotoCam_UpdateView ();
	else if (Observer_Active ())
		Observer_UpdateView ();
}

/*
==================
V_RestoreAngles

Resets the viewentity angles to the last values received from the server
(undoing the manual adjustments performed by V_CalcRefdef)
==================
*/
void V_RestoreAngles (void)
{
	entity_t *ent = &cl.entities[cl.viewentity];
	VectorCopy (ent->msg_angles[0], ent->angles);
}

/*
=============
V_SetupFrame
=============
*/
void V_SetupFrame (void)
{
	V_UpdateBlend ();
	if (!con_forcedup)
	{
		if (cl.intermission)
			V_CalcIntermissionRefdef ();
		else if (!cl.paused || PhotoCam_Active () || Observer_Active ())
			V_CalcRefdef ();
	}
}

/*
==================
V_RenderView

The player's clipping box goes from (-16 -16 -24) to (16 16 32) from
the entity origin, so any view position inside that will be valid
==================
*/
extern vrect_t scr_vrect;

void V_RenderView (task_handle_t begin_rendering_task, task_handle_t setup_frame_task, task_handle_t draw_done_task)
{
	if (con_forcedup)
	{
		return;
	}

	if (needs_relink)
	{
		CL_FinishRelink ();
	}

	R_RenderView (begin_rendering_task, setup_frame_task, draw_done_task);
	return;
}

/*
==============================================================================

    INIT

==============================================================================
*/

/*
=============
V_Init
=============
*/
void V_Init (void)
{
	Cmd_AddCommand ("v_cshift", V_cshift_f);
	Cmd_AddCommand ("bf", V_BonusFlash_f);
	Cmd_AddCommand ("centerview", V_StartPitchDrift);

	Cvar_RegisterVariable (&v_centermove);
	Cvar_RegisterVariable (&v_centerspeed);

	Cvar_RegisterVariable (&v_iyaw_cycle);
	Cvar_RegisterVariable (&v_iroll_cycle);
	Cvar_RegisterVariable (&v_ipitch_cycle);
	Cvar_RegisterVariable (&v_iyaw_level);
	Cvar_RegisterVariable (&v_iroll_level);
	Cvar_RegisterVariable (&v_ipitch_level);

	Cvar_RegisterVariable (&v_idlescale);
	Cvar_RegisterVariable (&crosshair);
	Cvar_RegisterVariable (&crosshair_def);
	Cvar_RegisterVariable (&crosshair_size);
	Cvar_RegisterVariable (&crosshair_color);
	Cvar_RegisterVariable (&crosshair_alpha);
	Cvar_RegisterVariable (&gl_cshiftpercent);
	Cvar_RegisterVariable (&gl_cshiftpercent_contents); // QuakeSpasm
	Cvar_RegisterVariable (&gl_cshiftpercent_damage);   // QuakeSpasm
	Cvar_RegisterVariable (&gl_cshiftpercent_bonus);    // QuakeSpasm
	Cvar_RegisterVariable (&gl_cshiftpercent_powerup);  // QuakeSpasm

	Cvar_RegisterVariable (&scr_ofsx);
	Cvar_RegisterVariable (&scr_ofsy);
	Cvar_RegisterVariable (&scr_ofsz);
	Cvar_RegisterVariable (&cl_rollspeed);
	Cvar_RegisterVariable (&cl_rollangle);
	Cvar_RegisterVariable (&cl_bob);
	Cvar_RegisterVariable (&cl_bobcycle);
	Cvar_RegisterVariable (&cl_bobup);

	Cvar_RegisterVariable (&v_kicktime);
	Cvar_RegisterVariable (&v_kickroll);
	Cvar_RegisterVariable (&v_kickpitch);
	Cvar_RegisterVariable (&v_gunkick); // johnfitz

	Cvar_RegisterVariable (&r_viewmodel_quake); // MarkV
}
