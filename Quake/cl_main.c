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
// cl_main.c  -- client main loop

#include "quakedef.h"
#include "bgmusic.h"
#include "photocam.h"
#include "observer.h"
#include "rt_light_volume_local.h"
#include "r_gpu_part.h"
#include "r_pinned_nails.h"
#include "r_fluid_fx.h"
#include "r_water_splash_math.h"
#include "rt_weapon_fx.h"
#include "rt_weapons.h"
#include "qr_physics.h"
#include "tasks.h"
#include "../shared/rt_frame_policy.h"
#include "../shared/rt_viewmodel_math.h"

extern int SV_HullPointContents (hull_t *hull, int num, vec3_t p);

// we need to declare some mouse variables here, because the menu system
// references them.

// these two are not intended to be set directly
cvar_t cl_name = {"_cl_name", "player", CVAR_ARCHIVE};
cvar_t cl_color = {"_cl_color", "0", CVAR_ARCHIVE};

cvar_t cl_shownet = {"cl_shownet", "0", CVAR_NONE}; // can be 0, 1, or 2
cvar_t cl_nolerp = {"cl_nolerp", "0", CVAR_NONE};

cvar_t cfg_unbindall = {"cfg_unbindall", "1", CVAR_ARCHIVE};

cvar_t lookspring = {"lookspring", "0", CVAR_ARCHIVE};
cvar_t lookstrafe = {"lookstrafe", "0", CVAR_ARCHIVE};
cvar_t sensitivity = {"sensitivity", "3", CVAR_ARCHIVE};

cvar_t m_pitch = {"m_pitch", "0.022", CVAR_ARCHIVE};
cvar_t m_yaw = {"m_yaw", "0.022", CVAR_ARCHIVE};
cvar_t m_forward = {"m_forward", "1", CVAR_ARCHIVE};
cvar_t m_side = {"m_side", "0.8", CVAR_ARCHIVE};

cvar_t cl_maxpitch = {"cl_maxpitch", "90", CVAR_ARCHIVE};  // johnfitz -- variable pitch clamping
cvar_t cl_minpitch = {"cl_minpitch", "-90", CVAR_ARCHIVE}; // johnfitz -- variable pitch clamping

cvar_t cl_startdemos = {"cl_startdemos", "1", CVAR_ARCHIVE};

client_static_t cls;
client_state_t  cl;
// FIXME: put these on hunk?
lightstyle_t    cl_lightstyle[MAX_LIGHTSTYLES];
dlight_t        cl_dlights[MAX_DLIGHTS];

int        cl_numvisedicts;
int        cl_maxvisedicts;
entity_t **cl_visedicts;

extern cvar_t r_lerpmodels, r_lerpmove; // johnfitz
extern float  host_netinterval;         // Spike
extern cvar_t rt_muzzleoffs_x, rt_muzzleoffs_y, rt_muzzleoffs_z;
extern cvar_t rt_viewm_pos, rt_viewm_scale;
extern qboolean rt_lavaeffects;
extern float    rt_viewmodel_depth_near;
extern float    rt_viewmodel_depth_far;

qboolean needs_relink;

#ifdef PSET_SCRIPT
void CL_ClearTrailStates (void)
{
	int i;
	for (i = 0; i < cl.num_statics; i++)
	{
		PScript_DelinkTrailstate (&(cl.static_entities[i]->trailstate));
		PScript_DelinkTrailstate (&(cl.static_entities[i]->emitstate));
	}
	for (i = 0; i < cl.max_edicts; i++)
	{
		PScript_DelinkTrailstate (&(cl.entities[i].trailstate));
		PScript_DelinkTrailstate (&(cl.entities[i].emitstate));
	}
	for (i = 0; i < MAX_BEAMS; i++)
	{
		PScript_DelinkTrailstate (&(cl_beams[i].trailstate));
	}
}
#endif

void CL_FreeState (void)
{
	int i;
	for (i = 0; i < MAX_CL_STATS; i++)
		Mem_Free (cl.statss[i]);
	PR_ClearProgs (&cl.qcvm);
	for (i = 0; i < cl.max_edicts; ++i)
		SDL_DestroyMutex (cl.entities[i].lightcache.mutex);
	Mem_Free (cl.entities);
	for (i = 0; i < cl.num_statics; ++i)
		SDL_DestroyMutex (cl.static_entities[i]->lightcache.mutex);
	for (i = 0; i < cl.num_statics; i += 64)
		Mem_Free (cl.static_entities[i]);
	Mem_Free (cl.static_entities);
	Mem_Free (cl.scores);
	for (i = 0; i < MAX_PARTICLETYPES; ++i)
		Mem_Free (cl.particle_precache[i].name);
	for (i = 0; i < cl.num_efragallocs; ++i)
		Mem_Free (cl.efrag_allocs[i]);
	Mem_Free (cl.efrag_allocs);
	memset (&cl, 0, sizeof (cl));
}

static void CL_ResetRtViewState (void)
{
	V_ResetRtEffects ();
	rt_lavaeffects = false;
	rt_viewmodel_depth_near = 0.0f;
	rt_viewmodel_depth_far = 0.0f;
}

/*
=====================
CL_ClearState

=====================
*/
void CL_ClearState (void)
{
	RT_LightVolumeLocalReset ();
	if (!sv.active)
		Host_ClearMemory ();

	// wipe the entire cl structure
	CL_FreeState ();

	needs_relink = false;

	r_vieworg_valid = false;

	SZ_Clear (&cls.message);

	// clear other arrays
	memset (cl_dlights, 0, sizeof (cl_dlights));
	memset (cl_lightstyle, 0, sizeof (cl_lightstyle));
	memset (cl_temp_entities, 0, sizeof (cl_temp_entities));
	memset (cl_beams, 0, sizeof (cl_beams));

	CL_ResetRtViewState ();
	R_GpuParticles_Clear ();
	R_FluidFX_Clear ();
	QR_Physics_ClearRagdolls ();

	// johnfitz -- cl_entities is now dynamically allocated
	cl.max_edicts = CLAMP (MIN_EDICTS, (int)max_edicts.value, MAX_EDICTS);
	cl.entities = (entity_t *)Mem_Alloc (cl.max_edicts * sizeof (entity_t));
	// johnfitz
	for (int i = 0; i < cl.max_edicts; ++i)
		cl.entities[i].lightcache.mutex = SDL_CreateMutex ();

#ifdef PSET_SCRIPT
	// Spike -- this stuff needs to get reset to defaults.
	PScript_Shutdown ();
#endif
}

/*
=====================
CL_Disconnect

Sends a disconnect message to the server
This is also called on Host_Error, so it shouldn't cause any errors
=====================
*/
void CL_Disconnect (void)
{
	RT_LightVolumeLocalReset ();
	if (key_dest == key_message)
		Key_EndChat (); // don't get stuck in chat mode

	// stop sounds (especially looping!)
	S_StopAllSounds (true);
	BGM_Stop ();
	CDAudio_Stop ();

	// if running a local server, shut it down
	if (cls.demoplayback)
		CL_StopPlayback ();
	else if (cls.state == ca_connected)
	{
		if (cls.demorecording)
			CL_Stop_f ();

		Con_DPrintf ("Sending clc_disconnect\n");
		SZ_Clear (&cls.message);
		MSG_WriteByte (&cls.message, clc_disconnect);
		NET_SendUnreliableMessage (cls.netcon, &cls.message);
		SZ_Clear (&cls.message);
		NET_Close (cls.netcon);
		cls.netcon = NULL;

		cls.state = ca_disconnected;
		if (sv.active)
			Host_ShutdownServer (false);
	}

	cls.demoplayback = cls.timedemo = false;
	cls.demopaused = false;
	cls.signon = 0;
	cls.netcon = NULL;
	cl.intermission = 0;
	cl.worldmodel = NULL;
	cl.sendprespawn = false;

	CL_ResetRtViewState ();
	R_GpuParticles_Clear ();
	R_FluidFX_Clear ();
	QR_Physics_ClearRagdolls ();
}

void CL_Disconnect_f (void)
{
	CL_Disconnect ();
	if (sv.active)
		Host_ShutdownServer (false);
}

/*
=====================
CL_EstablishConnection

Host should be either "local" or a net address to be passed on
=====================
*/
void CL_EstablishConnection (const char *host)
{
	if (cls.state == ca_dedicated)
		return;

	if (cls.demoplayback)
		return;

	CL_Disconnect ();

	cls.netcon = NET_Connect (host);
	if (!cls.netcon)
		Host_Error ("CL_Connect: connect failed");
	Con_DPrintf ("CL_EstablishConnection: connected to %s\n", host);

	cls.demonum = -1; // not in the demo loop now
	cls.state = ca_connected;
	cls.signon = 0;                        // need all the signon messages before playing
	MSG_WriteByte (&cls.message, clc_nop); // NAT Fix from ProQuake
}

void CL_SendInitialUserinfo (void *ctx, const char *key, const char *val)
{
	if (*key == '*')
		return; // servers don't like that sort of userinfo key
	if (!strcmp (key, "name"))
		return; // already unconditionally sent earlier.
	MSG_WriteByte (&cls.message, clc_stringcmd);
	MSG_WriteString (&cls.message, va ("setinfo \"%s\" \"%s\"\n", key, val));
}
/*
=====================
CL_SignonReply

An svc_signonnum has been received, perform a client side setup
=====================
*/
void CL_SignonReply (void)
{
	char str[8192];

	Con_DPrintf ("CL_SignonReply: %i\n", cls.signon);

	switch (cls.signon)
	{
	case 1:
		MSG_WriteByte (&cls.message, clc_stringcmd);
		MSG_WriteString (&cls.message, va ("name \"%s\"\n", cl_name.string));

		cl.sendprespawn = true;
		break;

	case 2:
		MSG_WriteByte (&cls.message, clc_stringcmd);
		MSG_WriteString (&cls.message, va ("color %i %i\n", ((int)cl_color.value) >> 4, ((int)cl_color.value) & 0x0f));

		if (*cl.serverinfo)
			Info_Enumerate (cls.userinfo, CL_SendInitialUserinfo, NULL);

		MSG_WriteByte (&cls.message, clc_stringcmd);
		sprintf (str, "spawn %s", cls.spawnparms);
		MSG_WriteString (&cls.message, str);
		break;

	case 3:
		MSG_WriteByte (&cls.message, clc_stringcmd);
		MSG_WriteString (&cls.message, "begin");
		break;

	case 4:
		SCR_EndLoadingPlaque (); // allow normal screen updates
		break;
	}
}

/*
=====================
CL_NextDemo

Called to play the next demo in the demo loop
=====================
*/
void CL_NextDemo (void)
{
	char str[1024];

	if (cls.demonum == -1)
		return; // don't play demos

	if (!cls.demos[cls.demonum][0] || cls.demonum == MAX_DEMOS)
	{
		cls.demonum = 0;
		if (!cls.demos[cls.demonum][0])
		{
			Con_Printf ("No demos listed with startdemos\n");
			cls.demonum = -1;
			CL_Disconnect ();
			return;
		}
	}

	SCR_BeginLoadingPlaque ();

	sprintf (str, "playdemo %s\n", cls.demos[cls.demonum]);
	Cbuf_InsertText (str);
	cls.demonum++;
}

/*
==============
CL_PrintEntities_f
==============
*/
void CL_PrintEntities_f (void)
{
	entity_t *ent;
	int       i;

	if (cls.state != ca_connected)
		return;

	for (i = 0, ent = cl.entities; i < cl.num_entities; i++, ent++)
	{
		Con_Printf ("%3i:", i);
		if (!ent->model)
		{
			Con_Printf ("EMPTY\n");
			continue;
		}
		Con_Printf (
			"%s:%2i  (%5.1f,%5.1f,%5.1f) [%5.1f %5.1f %5.1f]\n", ent->model->name, ent->frame, ent->origin[0], ent->origin[1], ent->origin[2], ent->angles[0],
			ent->angles[1], ent->angles[2]);
	}
}

/*
===============
CL_AllocDlight
===============
*/
dlight_t *CL_AllocDlight (int key)
{
	int       i;
	dlight_t *dl;

	// first look for an exact key match
	if (key)
	{
		dl = cl_dlights;
		for (i = 0; i < MAX_DLIGHTS; i++, dl++)
		{
			if (dl->key == key)
			{
				memset (dl, 0, sizeof (*dl));
				dl->key = key;
				RT_INIT_DEFAULT_LIGHT_COLOR (dl->color);
				return dl;
			}
		}
	}

	// then look for anything else
	dl = cl_dlights;
	for (i = 0; i < MAX_DLIGHTS; i++, dl++)
	{
		if (dl->die < cl.time)
		{
			memset (dl, 0, sizeof (*dl));
			dl->key = key;
			RT_INIT_DEFAULT_LIGHT_COLOR (dl->color);
			return dl;
		}
	}

	dl = &cl_dlights[0];
	memset (dl, 0, sizeof (*dl));
	dl->key = key;
	RT_INIT_DEFAULT_LIGHT_COLOR (dl->color);
	return dl;
}

/*
===============
CL_DecayLights

===============
*/
void CL_DecayLights (void)
{
	int       i;
	dlight_t *dl;
	float     time;

	time = cl.time - cl.oldtime;
	if (time < 0)
		return;

	dl = cl_dlights;
	for (i = 0; i < MAX_DLIGHTS; i++, dl++)
	{
		if (dl->die < cl.time || !dl->radius)
			continue;

		dl->radius -= time * dl->decay;
		if (dl->radius < 0)
			dl->radius = 0;
	}
}

/*
===============
CL_LerpPoint

Determines the fraction between the last two messages that the objects
should be put at.
===============
*/
float CL_LerpPoint (void)
{
	float f, frac;

	// Photocam and the camera observer hold the clock: no lerp
	// may pull cl.time forward while the world is meant to stand still.
	if (PhotoCam_Frozen () || Observer_Frozen ())
		return 1;

	f = cl.mtime[0] - cl.mtime[1];

	if (!f || cls.timedemo || (sv.active && !host_netinterval))
	{
		cl.time = cl.mtime[0];
		return 1;
	}

	if (f > 0.1) // dropped packet, or start of demo
	{
		cl.mtime[1] = cl.mtime[0] - 0.1;
		f = 0.1;
	}

	frac = (cl.time - cl.mtime[1]) / f;

	if (frac < 0)
	{
		if (frac < -0.01)
			cl.time = cl.mtime[1];
		frac = 0;
	}
	else if (frac > 1)
	{
		if (frac > 1.01)
			cl.time = cl.mtime[0];
		frac = 1;
	}

	// johnfitz -- better nolerp behavior
	if (cl_nolerp.value)
		return 1;
	// johnfitz

	return frac;
}

static qboolean CL_LerpEntity (entity_t *ent, vec3_t org, vec3_t ang, float frac)
{
	float    f, d;
	int      j;
	vec3_t   delta;
	qboolean teleported = false;
	// figure out the pos+angles of the parent
	if (ent->forcelink)
	{ // the entity was not updated in the last message
		// so move to the final spot
		VectorCopy (ent->msg_origins[0], org);
		VectorCopy (ent->msg_angles[0], ang);
	}
	else
	{ // if the delta is large, assume a teleport and don't lerp
		f = frac;
		for (j = 0; j < 3; j++)
		{
			delta[j] = ent->msg_origins[0][j] - ent->msg_origins[1][j];
			if (delta[j] > 100 || delta[j] < -100)
			{
				f = 1;             // assume a teleportation, not a motion
				teleported = true; // johnfitz -- don't lerp teleports
			}
		}

		// johnfitz -- don't cl_lerp entities that will be r_lerped
		if (r_lerpmove.value && (ent->lerpflags & LERP_MOVESTEP))
			f = 1;
		// johnfitz

		// interpolate the origin and angles
		for (j = 0; j < 3; j++)
		{
			org[j] = ent->msg_origins[1][j] + f * delta[j];

			d = ent->msg_angles[0][j] - ent->msg_angles[1][j];
			if (d > 180)
				d -= 360;
			else if (d < -180)
				d += 360;
			ang[j] = ent->msg_angles[1][j] + f * d;
		}
	}
	return teleported;
}

static qboolean CL_AttachEntity (entity_t *ent, float frac)
{
	entity_t    *parent;
	vec3_t       porg, pang;
	vec3_t       paxis[3];
	vec3_t       tmp, fwd, up;
	unsigned int tagent = ent->netstate.tagentity;
	int          runaway = 0;

	while (1)
	{
		if (!tagent)
			return true; // nothing to do.
		if (runaway++ == 10 || tagent >= (unsigned int)cl.num_entities)
			return false; // parent isn't valid
		parent = &cl.entities[tagent];

		if (tagent == cl.viewentity)
			ent->eflags |= EFLAGS_EXTERIORMODEL;

		if (!parent->model)
			return false;
		if (0) // tagent < ent-cl_entities)
		{
			tagent = parent->netstate.tagentity;
			VectorCopy (parent->origin, porg);
			VectorCopy (parent->angles, pang);
		}
		else
		{
			tagent = parent->netstate.tagentity;
			CL_LerpEntity (parent, porg, pang, frac);
		}

		// FIXME: this code needs to know the exact lerp info of the underlaying model.
		// however for some idiotic reason, someone decided to figure out what should be displayed somewhere far removed from the code that deals with timing
		// so we have absolutely no way to get a reliable origin
		// in the meantime, r_lerpmove 0; r_lerpmodels 0
		// you might be able to work around it by setting the attached entity to movetype_step to match the attachee, and to avoid EF_MUZZLEFLASH.
		// personally I'm just going to call it a quakespasm bug that I cba to fix.

		// FIXME: update porg+pang according to the tag index (we don't support md3s/iqms, so we don't need to do anything here yet)

		if (parent->model && parent->model->type == mod_alias)
			pang[0] *= -1;
		AngleVectors (pang, paxis[0], paxis[1], paxis[2]);

		if (ent->model && ent->model->type == mod_alias)
			ent->angles[0] *= -1;
		AngleVectors (ent->angles, fwd, tmp, up);

		// transform the origin
		VectorMA (parent->origin, ent->origin[0], paxis[0], tmp);
		VectorMA (tmp, -ent->origin[1], paxis[1], tmp);
		VectorMA (tmp, ent->origin[2], paxis[2], ent->origin);

		// transform the forward vector
		VectorMA (vec3_origin, fwd[0], paxis[0], tmp);
		VectorMA (tmp, -fwd[1], paxis[1], tmp);
		VectorMA (tmp, fwd[2], paxis[2], fwd);
		// transform the up vector
		VectorMA (vec3_origin, up[0], paxis[0], tmp);
		VectorMA (tmp, -up[1], paxis[1], tmp);
		VectorMA (tmp, up[2], paxis[2], up);
		// regenerate the new angles.
		VectorAngles (fwd, up, ent->angles);
		if (ent->model && ent->model->type == mod_alias)
			ent->angles[0] *= -1;

		ent->eflags |= parent->netstate.eflags & (EFLAGS_VIEWMODEL | EFLAGS_EXTERIORMODEL);
	}
}

/*
===============
CL_ResetTrail
===============
*/
static void CL_ResetTrail (entity_t *ent)
{
	ent->traildelay = 1.f / 72.f;
	VectorCopy (ent->origin, ent->trailorg);
}

/*
===============
CL_RocketTrail

Rate-limiting wrapper over R_RocketTrail
===============
*/
static void CL_RocketTrail (entity_t *ent, int type)
{
	ent->traildelay -= cl.time - cl.oldtime;
	if (ent->traildelay > 0.f)
		return;
	R_RocketTrail (ent->trailorg, ent->origin, type);

	R_SmokeTrail (ent->trailorg, ent->origin,
		R_SmokeTrailScale (ent->model ? ent->model->name : NULL, type));

	ent->traildelay = q_max (0.f, ent->traildelay + 1.f / 72.f);
	VectorCopy (ent->origin, ent->trailorg);
}

static void RT_OffsetFromCamera (vec3_t out_position, float offset_right, float offset_up, float offset_forward)
{
	// start with camera position
	VectorCopy (r_origin, out_position);

	// set desired position
	VectorMA (out_position, offset_right, vright, out_position);
	VectorMA (out_position, offset_up, vup, out_position);
	VectorMA (out_position, offset_forward, vpn, out_position);

	vec3_t tolight;
	VectorSubtract (out_position, r_origin, tolight);
	const float len = VectorLength (tolight);
	VectorScale (tolight, 1.0f / len, tolight);

	if (len > 0.01f)
	{
		const float fraction = 0.7f;

		vec3_t end;
		VectorMA (r_origin, len / fraction, tolight, end);

		// trace line, if hit something, smoothly offset to camera
		vec3_t hitpoint;
		TraceLine (r_origin, end, hitpoint);

		vec3_t delta;
		VectorSubtract (hitpoint, r_origin, delta);
		float disttoend = CLAMP (0.0f, VectorLength (delta), len / fraction);

		VectorMA (r_origin, fraction * disttoend, tolight, out_position);
	}
}

void CL_FinishRelink (void)
{
	if (!needs_relink)
		return;

	CL_RelinkEntities ();
	needs_relink = false;
}

#ifndef PSET_SCRIPT
#define PScript_EntParticleTrail(a, b, c) 1
#endif

static void CL_TrackFlyingSpike (int entnum, const entity_t *ent)
{
	if (ent->model->type != mod_alias)
		return;

	if (!strcmp (ent->model->name, "progs/spike.mdl"))
		R_GpuParticles_TrackSpikeEntity (entnum, ent->origin, ent->msg_origins[1], ent->angles, 0);
	else if (!strcmp (ent->model->name, "progs/s_spike.mdl"))
		R_GpuParticles_TrackSpikeEntity (entnum, ent->origin, ent->msg_origins[1], ent->angles, 1);
}

static void CL_RelinkModelTrail (vec3_t oldorg, entity_t *ent)
{
	static const struct
	{
		int         flag;
		int         type;
		const char *name;
		qboolean    useNewParticles;
	} kTrails[] = {
		{EF_GIB, 2, "TR_BLOOD", true},
		{EF_ZOMGIB, 4, "TR_SLIGHTBLOOD", true},
		{EF_TRACER, 3, "TR_WIZSPIKE", false},
		{EF_TRACER2, 5, "TR_KNIGHTSPIKE", false},
		{EF_ROCKET, 0, "TR_ROCKET", false},
		{EF_GRENADE, 1, "TR_GRENADE", false},
		{EF_TRACER3, 6, "TR_VORESPIKE", false},
	};

	for (size_t i = 0; i < sizeof (kTrails) / sizeof (kTrails[0]); i++)
	{
		if (ent->model->flags & kTrails[i].flag)
		{
			if ((kTrails[i].useNewParticles && R_GpuParticles_BloodMode () > 0) ||
			    PScript_EntParticleTrail (oldorg, ent, kTrails[i].name))
				CL_RocketTrail (ent, kTrails[i].type);
			return;
		}
	}
}

static void CL_ResolveWaterSurfacePoint (const vec3_t outside, const vec3_t inside, vec3_t outSurface)
{
	vec3_t lo, hi, mid;

	VectorCopy (outside, lo);
	VectorCopy (inside, hi);
	for (int step = 0; step < 6; step++)
	{
		VectorAdd (lo, hi, mid);
		VectorScale (mid, 0.5f, mid);
		if (R_WaterSplash_IsLiquidContents (SV_HullPointContents (&cl.worldmodel->hulls[0], 0, mid)))
			VectorCopy (mid, hi);
		else
			VectorCopy (mid, lo);
	}
	VectorCopy (hi, outSurface);
}

static void CL_ResolveEntitySplashVelocity (int entnum, const entity_t *ent, const vec3_t oldorg, float frametime, vec3_t outVel)
{
	VectorCopy (vec3_origin, outVel);
	if (entnum == cl.viewentity && !cls.demoplayback)
	{
		VectorCopy (cl.velocity, outVel);
		return;
	}

	if (cl.mtime[0] > cl.mtime[1])
	{
		const float dt = (float)(cl.mtime[0] - cl.mtime[1]);
		if (dt > 1e-4f)
		{
			VectorSubtract (ent->msg_origins[0], ent->msg_origins[1], outVel);
			VectorScale (outVel, 1.0f / dt, outVel);
			if (VectorLength (outVel) >= 1.0f)
				return;
		}
	}

	if (frametime > 1e-4f)
	{
		VectorSubtract (ent->origin, oldorg, outVel);
		VectorScale (outVel, 1.0f / frametime, outVel);
	}
}

static void CL_CheckEntityWaterSplash (int entnum, entity_t *ent, const vec3_t oldorg, float frametime)
{
	if (cl.worldmodel == NULL || cl.paused)
		return;

	vec3_t probe;
	VectorCopy (ent->origin, probe);
	const int currContents = SV_HullPointContents (&cl.worldmodel->hulls[0], 0, probe);

	if (ent->forcelink || (ent->lerpflags & LERP_RESETMOVE) || !ent->water_contents_valid)
	{
		ent->water_contents = currContents;
		ent->water_contents_valid = true;
		return;
	}

	if (ent->water_contents == CONTENTS_EMPTY && R_WaterSplash_IsLiquidContents (currContents))
	{
		vec3_t vel, surfacePos;
		CL_ResolveEntitySplashVelocity (entnum, ent, oldorg, frametime, vel);

		const float speed = R_WaterSplash_ComputeSpeed (vel);
		const float volume = R_WaterSplash_ComputeSoundVolume (speed);
		if (volume > 0.0f && (cl.time - ent->last_water_splash_time >= R_WATER_SPLASH_COOLDOWN_SEC))
		{
			ent->last_water_splash_time = cl.time;
			CL_ResolveWaterSurfacePoint (oldorg, ent->origin, surfacePos);

			sfx_t *splashSfx = S_PrecacheSound ("misc/h2ohit1.wav");
			if (splashSfx != NULL)
				S_StartSound (entnum, 0, splashSfx, surfacePos, volume, R_WATER_SPLASH_SOUND_ATTENUATION);

			R_GpuParticles_WaterSplash (surfacePos, vel, currContents);
		}
	}

	ent->water_contents = currContents;
}

static void CL_CheckEntityScreenLiquids (entity_t *ent, unsigned int modelflags)
{
	if ((modelflags & (EF_GIB | EF_ZOMGIB)) && ent->forcelink &&
	    cl.stats[STAT_HEALTH] > 0 && !RT_ScreenLiquids_IsAcidSuppressingBlood ())
	{
		vec3_t      delta, impact, normal;
		VectorSubtract (ent->origin, r_refdef.vieworg, delta);
		const float dist = VectorLength (delta);
		if (dist < 160.0f && CL_TraceLine (r_refdef.vieworg, ent->origin, impact, normal, NULL) >= 0.99f)
		{
			const float s = RT_ScreenLiquids_ProximityStrength (dist, 160.0f, 0.0f, 1.0f);
			const int   gcnt = (dist < 64.0f && (modelflags & EF_ZOMGIB)) ? 2 : 1;
			const float gsize = 0.65f + 0.35f * s;
			RT_SplashBloodDropsPaced (gcnt, gsize, 0.40f);
		}
	}
	if ((modelflags & EF_TRACER) || (ent->model != NULL && !strcmp (ent->model->name, "progs/w_spike.mdl")))
	{
		RT_TrackAcidProjectile (ent->origin);
	}
}
/*
===============
CL_RelinkEntities
===============
*/
#define CL_RELINK_SLICE_SIZE 32

typedef enum
{
	CL_RELINK_SKIP = 0,
	CL_RELINK_ACTIVE,
	CL_RELINK_REMOVED,
	CL_RELINK_ATTACH,
} cl_relink_state_t;

typedef struct
{
	vec3_t   oldorg;
	uint32_t modelflags;
	uint8_t  state;
} cl_relink_result_t;

typedef struct
{
	float frac;
	float bobjrotate;
	float frametime;
	int   num_entities;
} cl_relink_ctx_t;

static cl_relink_result_t *cl_relink_results = NULL;
static int                 cl_relink_results_cap = 0;

static void CL_RelinkEntitiesRange (int start, int end, const cl_relink_ctx_t *ctx)
{
	for (int i = start; i < end; i++)
	{
		entity_t           *ent = &cl.entities[i];
		cl_relink_result_t *res = &cl_relink_results[i];

		res->state = CL_RELINK_SKIP;
		res->modelflags = 0u;
		if (!ent->model)
			continue;

		ent->eflags = ent->netstate.eflags;

		// if the object wasn't included in the last packet, remove it
		if (ent->msgtime != cl.mtime[0])
		{
			ent->model = NULL;
			ent->lerpflags |= LERP_RESETMOVE | LERP_RESETANIM; // johnfitz -- next time this entity slot is reused, the lerp will need to be reset
			ent->water_contents_valid = false;
			res->state = CL_RELINK_REMOVED;
			continue;
		}

		VectorCopy (ent->origin, res->oldorg);

		if (CL_LerpEntity (ent, ent->origin, ent->angles, ctx->frac))
			ent->lerpflags |= LERP_RESETMOVE;

		if (ent->netstate.tagentity)
		{
			res->state = CL_RELINK_ATTACH;
			continue;
		}

		const uint32_t modelflags = ((uint32_t)(ent->effects >> 24) & 0xffu) | (uint32_t)ent->model->flags;
		res->modelflags = modelflags;
		if (modelflags & EF_ROTATE)
			ent->angles[1] = ctx->bobjrotate;

		res->state = CL_RELINK_ACTIVE;
	}
}

static void CL_RelinkEntitiesSlice (int slice_index, void *raw)
{
	const cl_relink_ctx_t *ctx = (const cl_relink_ctx_t *)raw;
	const int              start = 1 + slice_index * CL_RELINK_SLICE_SIZE;
	const int              end = q_min (start + CL_RELINK_SLICE_SIZE, ctx->num_entities);

	if (start < end)
		CL_RelinkEntitiesRange (start, end, ctx);
}

#define RT_PROJ_VIS_MAX_ENTITIES 2048

typedef struct
{
	const qmodel_t *model;
	double          spawn_time;
	vec3_t          offset;
} rt_proj_vis_entry_t;

static rt_proj_vis_entry_t rt_proj_vis_entries[RT_PROJ_VIS_MAX_ENTITIES];
static double              rt_local_fire_time = -1.0;
static int                 rt_local_prev_ammo = -1;
static int                 rt_local_prev_weapon = -1;
static int                 rt_local_prev_vframe = 0;

static void RT_UpdateLocalFireTime (void)
{
	if (cls.signon < SIGNONS || cl.entities == NULL || cl.time < rt_local_fire_time)
	{
		rt_local_fire_time = -1.0;
		rt_local_prev_ammo = cl.stats[STAT_AMMO];
		rt_local_prev_weapon = cl.stats[STAT_ACTIVEWEAPON];
		rt_local_prev_vframe = cl.viewent.frame;
		return;
	}

	const entity_t *player = &cl.entities[cl.viewentity];
	const int       cur_ammo = cl.stats[STAT_AMMO];
	const int       cur_weapon = cl.stats[STAT_ACTIVEWEAPON];
	const int       cur_vframe = cl.viewent.frame;

	if ((player->effects & EF_MUZZLEFLASH) ||
	    (cur_weapon == rt_local_prev_weapon && cur_ammo < rt_local_prev_ammo) ||
	    (cur_vframe > 0 && rt_local_prev_vframe == 0))
	{
		rt_local_fire_time = cl.time;
	}

	rt_local_prev_ammo = cur_ammo;
	rt_local_prev_weapon = cur_weapon;
	rt_local_prev_vframe = cur_vframe;
}

static qboolean RT_CanOffsetModernProjectile (int ent_idx, const entity_t *ent, int modelflags)
{
	if (CVAR_TO_INT32 (rt_viewm_pos) != 1 || chase_active.value != 0.0f)
		return false;
	if (ent->model == NULL || ent->model->type == mod_brush || (modelflags & EF_ROTATE))
		return false;
	return ent_idx != cl.viewentity && ent_idx > cl.maxclients;
}

static void RT_ComputeModernMuzzleWorld (vec3_t eye, vec3_t fwd, vec3_t right, vec3_t up, vec3_t muzzle_world)
{
	const float            raw_scale = CVAR_TO_FLOAT (rt_viewm_scale);
	const float            vm_scale = raw_scale > 0.0f ? raw_scale : 1.0f;
	const int              variant = RT_WEAPONS_ModelVariant (cl.viewent.model);
	const char            *mname = cl.viewent.model ? cl.viewent.model->name : NULL;
	const rt_weapon_pose_t pose = RT_WEAPONS_GetPose (mname, 1, variant);
	vec3_t                 cam_fru;

	VectorCopy (eye, muzzle_world);
	if (RT_WeaponFX_GetActiveMuzzleLocal (cam_fru))
	{
		VectorMA (muzzle_world, cam_fru[0] / vm_scale, fwd, muzzle_world);
		VectorMA (muzzle_world, cam_fru[1] / vm_scale, right, muzzle_world);
		VectorMA (muzzle_world, cam_fru[2] / vm_scale, up, muzzle_world);
	}
	else
	{
		VectorMA (muzzle_world, 16.0f, fwd, muzzle_world);
		VectorMA (muzzle_world, pose.offset[1], right, muzzle_world);
		VectorMA (muzzle_world, pose.offset[2], up, muzzle_world);
	}

	VectorMA (muzzle_world, pose.muzzle_offset[0], fwd, muzzle_world);
	VectorMA (muzzle_world, pose.muzzle_offset[1], right, muzzle_world);
	VectorMA (muzzle_world, pose.muzzle_offset[2], up, muzzle_world);
}

static void RT_TryRecordModernProjectile (rt_proj_vis_entry_t *entry, const entity_t *ent)
{
	vec3_t eye, fwd, right, up, delta, muzzle_world;

	VectorCopy (cl.entities[cl.viewentity].origin, eye);
	eye[2] += cl.stats[STAT_VIEWHEIGHT];
	AngleVectors (cl.viewangles, fwd, right, up);
	VectorSubtract (ent->origin, eye, delta);

	const double since_fire = (rt_local_fire_time >= 0.0) ? (cl.time - rt_local_fire_time) : -1.0;
	if (!RT_WeaponProjectileSpawnMatch (delta, fwd, since_fire))
		return;

	RT_ComputeModernMuzzleWorld (eye, fwd, right, up, muzzle_world);
	VectorSubtract (muzzle_world, ent->origin, entry->offset);
	entry->spawn_time = cl.time;
	entry->model = ent->model;
}

static void RT_ApplyRightHandProjectileOffset (int ent_idx, entity_t *ent, int modelflags, vec3_t oldorg)
{
	if (ent_idx <= 0 || ent_idx >= RT_PROJ_VIS_MAX_ENTITIES)
		return;

	rt_proj_vis_entry_t *entry = &rt_proj_vis_entries[ent_idx];
	if (!RT_CanOffsetModernProjectile (ent_idx, ent, modelflags))
	{
		entry->model = NULL;
		return;
	}

	const qboolean newly_spawned = ent->forcelink || (ent->lerpflags & LERP_RESETMOVE);
	if (newly_spawned && entry->model != ent->model)
		RT_TryRecordModernProjectile (entry, ent);

	if (entry->model != ent->model || cl.time < entry->spawn_time)
	{
		entry->model = NULL;
		return;
	}

	const float frac_rem = RT_WeaponProjectileBlendFactor (cl.time - entry->spawn_time, RT_WEAPON_PROJ_BLEND_SEC);
	if (frac_rem <= 0.0f)
	{
		entry->model = NULL;
		return;
	}

	VectorMA (ent->origin, frac_rem, entry->offset, ent->origin);
	if (newly_spawned)
		VectorCopy (ent->origin, oldorg);
}

static void CL_RelinkOffsetLight (const entity_t *ent, dlight_t *dl)
{
	if (ent == &cl.entities[cl.viewentity])
	{
		RT_OffsetFromCamera (
			dl->origin,
			METRIC_TO_QUAKEUNIT (-0.25f),
			METRIC_TO_QUAKEUNIT (-0.4f),
			METRIC_TO_QUAKEUNIT (2.0f));
	}
}

static void CL_CommitEntityDlights (int i, entity_t *ent)
{
	dlight_t *dl;

	if (ent->effects & EF_MUZZLEFLASH)
	{
		dl = CL_AllocDlight (i);
#if RT_RENDERER
		if (ent == &cl.entities[cl.viewentity])
		{
			float right_offs = 0.0f;
			if (CVAR_TO_INT32 (rt_viewm_pos) == 1 && !chase_active.value)
			{
				const int              variant = RT_WEAPONS_ModelVariant (cl.viewent.model);
				const rt_weapon_pose_t pose = RT_WEAPONS_GetPose (cl.viewent.model ? cl.viewent.model->name : NULL, 1, variant);
				right_offs = pose.offset[1] + pose.muzzle_offset[1];
			}
			RT_OffsetFromCamera (
				dl->origin,
				CVAR_TO_FLOAT (rt_muzzleoffs_x) + right_offs,
				CVAR_TO_FLOAT (rt_muzzleoffs_y),
				CVAR_TO_FLOAT (rt_muzzleoffs_z));
		}
		else
#endif
		{
			VectorCopy (ent->origin, dl->origin);
			dl->origin[2] += 16;

			vec3_t fv, rv, uv;
			AngleVectors (ent->angles, fv, rv, uv);
			VectorMA (dl->origin, 18, fv, dl->origin);
		}

		dl->radius = 200 + (rand () & 31);
		dl->minlight = 32;
		dl->die = cl.time + 0.1;

		// johnfitz -- assume muzzle flash accompanied by muzzle flare, which looks bad when lerped
		if (r_lerpmodels.value != 2)
		{
			if (ent == &cl.entities[cl.viewentity])
				cl.viewent.lerpflags |= LERP_RESETANIM | LERP_RESETANIM2; // no lerping for two frames
			else
				ent->lerpflags |= LERP_RESETANIM | LERP_RESETANIM2; // no lerping for two frames
		}
		// johnfitz
	}

	if (ent->effects & EF_BRIGHTLIGHT)
	{
		dl = CL_AllocDlight (i);
		VectorCopy (ent->origin, dl->origin);
		dl->origin[2] += 16;
		dl->radius = 400 + (rand () & 31);
		dl->die = cl.time + 0.001;
		CL_RelinkOffsetLight (ent, dl);
	}
	if (ent->effects & EF_DIMLIGHT)
	{
		dl = CL_AllocDlight (i);
		VectorCopy (ent->origin, dl->origin);
		dl->radius = 200 + (rand () & 31);
		dl->die = cl.time + 0.001;
		CL_RelinkOffsetLight (ent, dl);
	}
	if (ent->effects & EF_QEX_QUADLIGHT)
	{
		dl = CL_AllocDlight (i);
		VectorCopy (ent->origin, dl->origin);
		dl->radius = 200 + (rand () & 31);
		dl->die = cl.time + 0.001;
		dl->color[0] = 0.7f;
		dl->color[1] = 0.7f;
		dl->color[2] = 1.0f;
		CL_RelinkOffsetLight (ent, dl);
	}
	if (ent->effects & EF_QEX_PENTALIGHT)
	{
		dl = CL_AllocDlight (i);
		VectorCopy (ent->origin, dl->origin);
		dl->radius = 200 + (rand () & 31);
		dl->die = cl.time + 0.001;
		dl->color[0] = 1.0f;
		dl->color[1] = 0.7f;
		dl->color[2] = 0.7f;
		CL_RelinkOffsetLight (ent, dl);
	}
}

static qboolean CL_CommitEntityTrailsAndEmit (int i, entity_t *ent, const float *oldorg, float frametime)
{
#ifdef PSET_SCRIPT
	if (cl.paused)
		;
	else if (ent->netstate.traileffectnum > 0 && ent->netstate.traileffectnum < MAX_PARTICLETYPES)
	{
		vec3_t axis[3];
		AngleVectors (ent->angles, axis[0], axis[1], axis[2]);
		PScript_ParticleTrail ((float *)oldorg, ent->origin, cl.particle_precache[ent->netstate.traileffectnum].index, frametime, i, axis, &ent->trailstate);
	}
	else if (ent->model->traileffect >= 0)
	{
		vec3_t axis[3];
		AngleVectors (ent->angles, axis[0], axis[1], axis[2]);
		PScript_ParticleTrail ((float *)oldorg, ent->origin, ent->model->traileffect, frametime, i, axis, &ent->trailstate);
	}
	else
#endif
		CL_RelinkModelTrail ((float *)oldorg, ent);

	ent->forcelink = false;

#ifdef PSET_SCRIPT
	if (ent->netstate.emiteffectnum > 0)
	{
		vec3_t axis[3];
		AngleVectors (ent->angles, axis[0], axis[1], axis[2]);
		if (ent->model->type == mod_alias)
			axis[0][2] *= -1; // stupid vanilla bug
		PScript_RunParticleEffectState (ent->origin, axis[0], frametime, cl.particle_precache[ent->netstate.emiteffectnum].index, &ent->emitstate);
	}
	else if (ent->model->emiteffect >= 0)
	{
		vec3_t axis[3];
		AngleVectors (ent->angles, axis[0], axis[1], axis[2]);
		if (ent->model->flags & MOD_EMITFORWARDS)
		{
			if (ent->model->type == mod_alias)
				axis[0][2] *= -1; // stupid vanilla bug
		}
		else
			VectorScale (axis[2], -1, axis[0]);
		PScript_RunParticleEffectState (ent->origin, axis[0], frametime, ent->model->emiteffect, &ent->emitstate);
		if (ent->model->flags & MOD_EMITREPLACE)
			return false;
	}
#endif
	(void)i;
	(void)frametime;
	return true;
}

static void CL_RelinkCommitEntity (int i, entity_t *ent, const cl_relink_result_t *res, const cl_relink_ctx_t *ctx)
{
	vec3_t   oldorg;
	uint32_t modelflags = res->modelflags;

	VectorCopy (res->oldorg, oldorg);

	if (res->state == CL_RELINK_ATTACH)
	{
		if (!CL_AttachEntity (ent, ctx->frac))
			return;
		modelflags = ((uint32_t)(ent->effects >> 24) & 0xffu) | (uint32_t)ent->model->flags;
		if (modelflags & EF_ROTATE)
			ent->angles[1] = ctx->bobjrotate;
	}

	RT_ApplyRightHandProjectileOffset (i, ent, (int)modelflags, oldorg);

	CL_TrackFlyingSpike (i, ent);
	R_FluidFX_TrackEntity (i, ent);
	CL_CheckEntityScreenLiquids (ent, modelflags);
	CL_CheckEntityWaterSplash (i, ent, oldorg, ctx->frametime);

	if (ent->forcelink || ent->lerpflags & LERP_RESETMOVE)
		CL_ResetTrail (ent);

	if (ent->effects & EF_BRIGHTFIELD)
		R_EntityParticles (ent);

	CL_CommitEntityDlights (i, ent);

	if (!CL_CommitEntityTrailsAndEmit (i, ent, oldorg, ctx->frametime))
		return;

	// RT: don't ignore viewer
#if !RT_RENDERER
	if (i == cl.viewentity && !chase_active.value)
		return;
#endif

	if (cl_numvisedicts < cl_maxvisedicts)
	{
		cl_visedicts[cl_numvisedicts] = ent;
		cl_numvisedicts++;
	}
}

static void CL_RelinkCommit (const cl_relink_ctx_t *ctx)
{
	qboolean any_removed = false;

	for (int i = 1; i < ctx->num_entities; i++)
	{
		if (cl_relink_results[i].state == CL_RELINK_REMOVED)
		{
			any_removed = true;
			if (i < RT_PROJ_VIS_MAX_ENTITIES)
				rt_proj_vis_entries[i].model = NULL;
		}
	}

	if (any_removed)
		InvalidateTraceLineCache ();

	for (int i = 1; i < ctx->num_entities; i++)
	{
		const cl_relink_result_t *res = &cl_relink_results[i];
		if (res->state == CL_RELINK_ACTIVE || res->state == CL_RELINK_ATTACH)
			CL_RelinkCommitEntity (i, &cl.entities[i], res, ctx);
	}
}

void CL_RelinkEntities (void)
{
	int   i, j;
	float frac, d;
	float bobjrotate;
	float frametime;

	// determine partial update time
	frac = CL_LerpPoint ();

	frametime = cl.time - cl.oldtime;
	if (frametime < 0)
		frametime = 0;
	if (frametime > 0.1)
		frametime = 0.1;

	const int visedict_capacity = cl.num_entities + cl.num_statics + MAX_TEMP_ENTITIES + 64;

	if (cl_maxvisedicts < visedict_capacity)
	{
		cl_maxvisedicts = visedict_capacity;
		const size_t visedict_bytes = sizeof (uintptr_t) * (size_t)cl_maxvisedicts;
		cl_visedicts = (entity_t **)Mem_Realloc ((void *)cl_visedicts, visedict_bytes);
	}
	cl_numvisedicts = 0;

	//
	// interpolate player info
	//
	for (i = 0; i < 3; i++)
		cl.velocity[i] = cl.mvelocity[1][i] + frac * (cl.mvelocity[0][i] - cl.mvelocity[1][i]);

	if (cls.demoplayback)
	{
		// interpolate the angles
		for (j = 0; j < 3; j++)
		{
			d = cl.mviewangles[0][j] - cl.mviewangles[1][j];
			if (d > 180)
				d -= 360;
			else if (d < -180)
				d += 360;
			cl.viewangles[j] = cl.mviewangles[1][j] + frac * d;
		}
	}

	bobjrotate = anglemod (100 * cl.time);

	RT_UpdateLocalFireTime ();

	R_FluidFX_BeginFrame ();

	const int num_entities = (cl.entities != NULL) ? cl.num_entities : 0;
	if (num_entities > 1)
	{
		if (cl_relink_results_cap < num_entities)
		{
			cl_relink_results_cap = num_entities;
			cl_relink_results =
				(cl_relink_result_t *)Mem_Realloc (cl_relink_results, sizeof (*cl_relink_results) * (size_t)num_entities);
		}

		cl_relink_ctx_t ctx = {
			.frac = frac,
			.bobjrotate = bobjrotate,
			.frametime = frametime,
			.num_entities = num_entities,
		};

		if (num_entities >= 64 && Tasks_NumWorkers () > 1)
		{
			const int     num_slices = ((num_entities - 1) + CL_RELINK_SLICE_SIZE - 1) / CL_RELINK_SLICE_SIZE;
			task_handle_t task =
				Task_AllocateAndAssignIndexedFunc (CL_RelinkEntitiesSlice, num_slices, &ctx, sizeof (ctx));
			Task_Submit (task);
			Task_Join (task, SDL_MUTEX_MAXWAIT);
		}
		else
		{
			CL_RelinkEntitiesRange (1, num_entities, &ctx);
		}

		CL_RelinkCommit (&ctx);
	}

	// johnfitz -- lerping
	// ericw -- this was done before the upper 8 bits of cl.stats[STAT_WEAPON] were filled in, breaking on large maps like zendar.bsp
	if (cl.viewent.model != cl.model_precache[cl.stats[STAT_WEAPON]])
	{
		cl.viewent.lerpflags |= LERP_RESETANIM; // don't lerp animation across model changes
	}
	// johnfitz

	R_PinnedNails_UpdateClient ();
	R_FluidFX_CheckAxeSplash ();
	QR_Physics_OnClientRelink ();
}

#ifdef PSET_SCRIPT
int CL_GenerateRandomParticlePrecache (const char *pname)
{ // for dpp7 compat
	size_t i;
	pname = va ("%s", pname);
	for (i = 1; i < MAX_PARTICLETYPES; i++)
	{
		if (!cl.particle_precache[i].name)
		{
			cl.particle_precache[i].name = q_strdup (pname);
			cl.particle_precache[i].index = PScript_FindParticleType (cl.particle_precache[i].name);
			return i;
		}
		if (!strcmp (cl.particle_precache[i].name, pname))
			return i;
	}
	return 0;
}
#endif

/*
===============
CL_ReadFromServer

Read all incoming data from the server
===============
*/
int CL_ReadFromServer (void)
{
	int        ret;
	extern int num_temp_entities; // johnfitz
	int        num_beams = 0;     // johnfitz
	int        num_dlights = 0;   // johnfitz
	beam_t    *b;                 // johnfitz
	dlight_t  *l;                 // johnfitz
	int        i;                 // johnfitz

	cl.oldtime = cl.time;
	// Photocam and the camera observer freeze the client clock
	// with the server: their cameras run on host frames, and a frozen cl.time
	// holds every animation that reads it (textures, poses, particles) still.
	if (!PhotoCam_Frozen () && !Observer_Frozen ())
		cl.time += host_frametime;

	needs_relink = true;
	do
	{
		ret = CL_GetMessage ();
		if (ret == -1)
			Host_Error ("CL_ReadFromServer: lost server connection");
		if (!ret)
			break;

		cl.last_received_message = realtime;
		CL_ParseServerMessage ();
	} while (ret && cls.state == ca_connected);

	if (cl_shownet.value)
		Con_Printf ("\n");

	CL_RelinkEntities ();
	needs_relink = false;
	CL_UpdateTEnts ();

	// johnfitz -- devstats

	// visedicts
	if (cl_numvisedicts > 256 && dev_peakstats.visedicts <= 256)
		Con_DWarning ("%i visedicts exceeds standard limit of 256.\n", cl_numvisedicts);
	dev_stats.visedicts = cl_numvisedicts;
	dev_peakstats.visedicts = q_max (cl_numvisedicts, dev_peakstats.visedicts);

	// temp entities
	if (num_temp_entities > 64 && dev_peakstats.tempents <= 64)
		Con_DWarning ("%i tempentities exceeds standard limit of 64 (max = %d).\n", num_temp_entities, MAX_TEMP_ENTITIES);
	dev_stats.tempents = num_temp_entities;
	dev_peakstats.tempents = q_max (num_temp_entities, dev_peakstats.tempents);

	// beams
	for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++)
		if (b->model && b->endtime >= cl.time)
			num_beams++;
	if (num_beams > 24 && dev_peakstats.beams <= 24)
		Con_DWarning ("%i beams exceeded standard limit of 24 (max = %d).\n", num_beams, MAX_BEAMS);
	dev_stats.beams = num_beams;
	dev_peakstats.beams = q_max (num_beams, dev_peakstats.beams);

	// dlights
	for (i = 0, l = cl_dlights; i < MAX_DLIGHTS; i++, l++)
		if (l->die >= cl.time && l->radius)
			num_dlights++;
	if (num_dlights > 32 && dev_peakstats.dlights <= 32)
		Con_DWarning ("%i dlights exceeded standard limit of 32 (max = %d).\n", num_dlights, MAX_DLIGHTS);
	dev_stats.dlights = num_dlights;
	dev_peakstats.dlights = q_max (num_dlights, dev_peakstats.dlights);

	// johnfitz

	//
	// bring the links up to date
	//
	return 0;
}

/*
=================
CL_UpdateViewAngles

Spike: split from CL_SendCmd, to do clientside viewangle changes separately from outgoing packets.
=================
*/
void CL_AccumulateCmd (void)
{
	if (cls.signon == SIGNONS)
	{
		// basic keyboard looking
		CL_AdjustAngles ();

		// accumulate movement from other devices
		IN_Move (&cl.pendingcmd);
	}

	cl.pendingcmd.seconds = cl.mtime[0] - cl.pendingcmd.servertime;
}

static void CL_ResetPendingCmd (double servertime)
{
	const usercmd_t zero_cmd = {0};

	cl.pendingcmd = zero_cmd;
	cl.pendingcmd.servertime = servertime;
}

/*
=================
CL_SendCmd
=================
*/
void CL_SendCmd (void)
{
	usercmd_t cmd;

	if (cls.state != ca_connected)
		return;

	// photocam / camera observer: while a free camera is
	// flying, the player stands still -- no movement commands reach the server
	// (the cameras read the movement keys and the mouse themselves), while
	// frame acks and reliable messages still flush as usual.
	if (!RT_ShouldSendClientMoveCmd (PhotoCam_Active () || Observer_Active ()))
	{
		CL_SendMove (NULL);
		CL_ResetPendingCmd (cl.time);
	}
	else
	{
		// get basic movement from keyboard
		CL_BaseMove (&cmd);

		// allow mice or other external controllers to add to the move
		cmd.forwardmove += cl.pendingcmd.forwardmove;
		cmd.sidemove += cl.pendingcmd.sidemove;
		cmd.upmove += cl.pendingcmd.upmove;
		cmd.sequence = cl.movemessages;
		cmd.servertime = cl.time;
		cmd.seconds = cmd.servertime - cl.pendingcmd.servertime;

		CL_FinishMove (&cmd);

		if (cls.signon == SIGNONS)
			CL_SendMove (&cmd); // send the unreliable message
		else
			CL_SendMove (NULL);
		CL_ResetPendingCmd (cmd.servertime);
	}

	if (cls.demoplayback)
	{
		SZ_Clear (&cls.message);
		return;
	}

	// send the reliable message
	if (!cls.message.cursize)
		return; // no message at all

	if (!NET_CanSendMessage (cls.netcon))
	{
		Con_DPrintf ("CL_SendCmd: can't send\n");
		return;
	}

	if (NET_SendMessage (cls.netcon, &cls.message) == -1)
		Host_Error ("CL_SendCmd: lost server connection");

	SZ_Clear (&cls.message);
}

/*
=============
CL_Tracepos_f -- johnfitz

display impact point of trace along VPN
=============
*/
void CL_Tracepos_f (void)
{
	vec3_t v, w;

	if (cls.state != ca_connected)
		return;

	VectorMA (r_refdef.vieworg, 8192.0, vpn, v);
	TraceLine (r_refdef.vieworg, v, w);

	if (VectorLength (w) == 0)
		Con_Printf ("Tracepos: trace didn't hit anything\n");
	else
		Con_Printf ("Tracepos: (%i %i %i)\n", (int)w[0], (int)w[1], (int)w[2]);
}

/*
=============
CL_Viewpos_f -- johnfitz

display client's position and angles
=============
*/
void CL_Viewpos_f (void)
{
	if (cls.state != ca_connected)
		return;
#if 0
	//camera position
	Con_Printf ("Viewpos: (%i %i %i) %i %i %i\n",
		(int)r_refdef.vieworg[0],
		(int)r_refdef.vieworg[1],
		(int)r_refdef.vieworg[2],
		(int)r_refdef.viewangles[PITCH],
		(int)r_refdef.viewangles[YAW],
		(int)r_refdef.viewangles[ROLL]);
#else
	// player position
	Con_Printf (
		"Viewpos: (%i %i %i) %i %i %i\n", (int)cl.entities[cl.viewentity].origin[0], (int)cl.entities[cl.viewentity].origin[1],
		(int)cl.entities[cl.viewentity].origin[2], (int)cl.viewangles[PITCH], (int)cl.viewangles[YAW], (int)cl.viewangles[ROLL]);
#endif
}

static void CL_ServerExtension_FullServerinfo_f (void)
{
	const char *newserverinfo = Cmd_Argv (1);
	memcpy (cl.serverinfo, newserverinfo, sizeof (cl.serverinfo)); // just replace it
}
static void CL_ServerExtension_ServerinfoUpdate_f (void)
{
	const char *newserverkey = Cmd_Argv (1);
	const char *newservervalue = Cmd_Argv (2);
	Info_SetKey (cl.serverinfo, sizeof (cl.serverinfo), newserverkey, newservervalue);
}

static void CL_UserinfoChanged (scoreboard_t *sb)
{
	char tmp[64];
	int  colors;
	Info_GetKey (sb->userinfo, "name", sb->name, sizeof (sb->name));

	Info_GetKey (sb->userinfo, "topcolor", tmp, sizeof (tmp));
	colors = (strtoul (tmp, NULL, 0) & 0xf) << 4;
	Info_GetKey (sb->userinfo, "bottomcolor", tmp, sizeof (tmp));
	colors |= strtoul (tmp, NULL, 0) & 0xf;

	if (colors != sb->colors)
	{
		sb->colors = colors;
		R_TranslateNewPlayerSkin (sb - cl.scores);
	}
}
static void CL_ServerExtension_FullUserinfo_f (void)
{
	int         slot = atoi (Cmd_Argv (1));
	const char *newserverinfo = Cmd_Argv (2);
	if (slot < cl.maxclients)
	{
		scoreboard_t *sb = &cl.scores[slot];
		strncpy (sb->userinfo, newserverinfo, sizeof (sb->userinfo) - 1); // just replace it
		CL_UserinfoChanged (sb);
	}
}
static void CL_ServerExtension_UserinfoUpdate_f (void)
{
	int         slot = atoi (Cmd_Argv (1));
	const char *newserverkey = Cmd_Argv (2);
	const char *newservervalue = Cmd_Argv (3);
	if (slot < cl.maxclients)
	{
		scoreboard_t *sb = &cl.scores[slot];
		Info_SetKey (sb->userinfo, sizeof (sb->userinfo), newserverkey, newservervalue);
		CL_UserinfoChanged (sb);
	}
}

/*
=================
CL_Init
=================
*/
void CL_Init (void)
{
	SZ_Alloc (&cls.message, 1024);

	CL_InitInput ();
	CL_InitTEnts ();

	Cvar_RegisterVariable (&cl_name);
	Cvar_RegisterVariable (&cl_color);
	Cvar_RegisterVariable (&cl_upspeed);
	Cvar_RegisterVariable (&cl_forwardspeed);
	Cvar_RegisterVariable (&cl_backspeed);
	Cvar_RegisterVariable (&cl_sidespeed);
	Cvar_RegisterVariable (&cl_movespeedkey);
	Cvar_RegisterVariable (&cl_yawspeed);
	Cvar_RegisterVariable (&cl_pitchspeed);
	Cvar_RegisterVariable (&cl_anglespeedkey);
	Cvar_RegisterVariable (&cl_shownet);
	Cvar_RegisterVariable (&cl_nolerp);
	Cvar_RegisterVariable (&lookspring);
	Cvar_RegisterVariable (&lookstrafe);
	Cvar_RegisterVariable (&sensitivity);

	Cvar_RegisterVariable (&cl_alwaysrun);

	Cvar_RegisterVariable (&m_pitch);
	Cvar_RegisterVariable (&m_yaw);
	Cvar_RegisterVariable (&m_forward);
	Cvar_RegisterVariable (&m_side);

	Cvar_RegisterVariable (&cfg_unbindall);

	Cvar_RegisterVariable (&cl_maxpitch); // johnfitz -- variable pitch clamping
	Cvar_RegisterVariable (&cl_minpitch); // johnfitz -- variable pitch clamping

	Cvar_RegisterVariable (&cl_startdemos);

	Cmd_AddCommand ("entities", CL_PrintEntities_f);
	Cmd_AddCommand ("disconnect", CL_Disconnect_f);
	Cmd_AddCommand ("record", CL_Record_f);
	Cmd_AddCommand ("stop", CL_Stop_f);
	Cmd_AddCommand ("playdemo", CL_PlayDemo_f);
	Cmd_AddCommand ("timedemo", CL_TimeDemo_f);
	Cmd_AddCommand ("rt_bench", CL_Bench_f);

	Cmd_AddCommand ("tracepos", CL_Tracepos_f); // johnfitz
	Cmd_AddCommand ("viewpos", CL_Viewpos_f);   // johnfitz

	// spike -- serverinfo stuff
	Cmd_AddCommand_ServerCommand ("fullserverinfo", CL_ServerExtension_FullServerinfo_f);
	Cmd_AddCommand_ServerCommand ("svi", CL_ServerExtension_ServerinfoUpdate_f);

	// spike -- userinfo stuff
	Cmd_AddCommand_ServerCommand ("fui", CL_ServerExtension_FullUserinfo_f);
	Cmd_AddCommand_ServerCommand ("ui", CL_ServerExtension_UserinfoUpdate_f);
}
