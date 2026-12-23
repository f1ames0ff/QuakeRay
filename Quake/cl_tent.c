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
// cl_tent.c -- client side temporary entities

#include "quakedef.h"
#include "rt_distortions.h"
#include "rt_effects.h"
#include "rt_weapon_fx.h"
#include "rt_weapons.h"
#include "r_fluid_fx.h"
#include "qr_physics.h"

extern cvar_t rt_viewm_pos;

int      num_temp_entities;
entity_t cl_temp_entities[MAX_TEMP_ENTITIES];
beam_t   cl_beams[MAX_BEAMS];

static sfx_t *cl_sfx_wizhit;
static sfx_t *cl_sfx_knighthit;
static sfx_t *cl_sfx_tink1;
static sfx_t *cl_sfx_ric1;
static sfx_t *cl_sfx_ric2;
static sfx_t *cl_sfx_ric3;
static sfx_t *cl_sfx_r_exp3;


/*
=================
CL_ParseTEnt
=================
*/
void CL_InitTEnts (void)
{
	cl_sfx_wizhit = S_PrecacheSound ("wizard/hit.wav");
	cl_sfx_knighthit = S_PrecacheSound ("hknight/hit.wav");
	cl_sfx_tink1 = S_PrecacheSound ("weapons/tink1.wav");
	cl_sfx_ric1 = S_PrecacheSound ("weapons/ric1.wav");
	cl_sfx_ric2 = S_PrecacheSound ("weapons/ric2.wav");
	cl_sfx_ric3 = S_PrecacheSound ("weapons/ric3.wav");
	cl_sfx_r_exp3 = S_PrecacheSound ("weapons/r_exp3.wav");
}

#ifdef PSET_SCRIPT
static void CL_SpawnBeamImpact (const char *impactname, vec3_t start, vec3_t end)
{
	vec3_t beamDir, extra, impact, normal;

	VectorSubtract (end, start, beamDir);
	if (VectorNormalize (beamDir) <= 1e-4f)
		return;
	VectorMA (end, 8.0f, beamDir, extra);
	if (CL_TraceLine (start, extra, impact, normal, NULL) >= 1.0f)
		return;

	if (CVAR_TO_BOOL (new_particles) && impactname != NULL && !strncmp (impactname, "TE_LIGHTNING", 12))
		R_GpuParticles_LightningImpact (impact, normal);
	else
		PScript_RunParticleEffectTypeString (impact, normal, 1, impactname);
}
#endif

/*
=================
CL_ParseBeam
=================
*/
void CL_UpdateBeam (qmodel_t *m, const char *trailname, const char *impactname, int ent, float *start, float *end)
{
	beam_t *b;
	int     i;
	vec3_t  effective_end;

	VectorCopy (end, effective_end);

	if (impactname != NULL && !strncmp (impactname, "TE_LIGHTNING", 12) && QR_PhysicsCore_HasActiveRagdolls ())
	{
		float rag_hit[3] = {0.0f, 0.0f, 0.0f};
		if (QR_PhysicsCore_SweepRagdolls (start, end, 4.5f, -1, NULL, rag_hit, NULL, NULL))
		{
			VectorCopy (rag_hit, effective_end);
#ifdef PSET_SCRIPT
			if (CVAR_TO_BOOL (new_particles))
				R_GpuParticles_LightningImpact (rag_hit, NULL);
#endif
			goto update_slot;
		}
	}

	R_FluidFX_OnBeam (start, end);

#ifdef PSET_SCRIPT
	CL_SpawnBeamImpact (impactname, start, effective_end);
#endif

update_slot:
	// override any beam with the same entity
	for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++)
		if (b->entity == ent)
		{
			b->entity = ent;
			b->model = m;
			b->endtime = cl.time + 0.2;
			VectorCopy (start, b->start);
			VectorCopy (effective_end, b->end);
			return;
		}

	// find a free beam
	for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++)
	{
		if (!b->model || b->endtime < cl.time)
		{
			b->entity = ent;
			b->model = m;
			b->endtime = cl.time + 0.2;
			VectorCopy (start, b->start);
			VectorCopy (effective_end, b->end);
			return;
		}
	}

	// johnfitz -- less spammy overflow message
	if (!dev_overflows.beams || dev_overflows.beams + CONSOLE_RESPAM_TIME < realtime)
	{
		Con_Printf ("Beam list overflow!\n");
		dev_overflows.beams = realtime;
	}
	// johnfitz
}

static void CL_ParseBeam (qmodel_t *m, const char *trailname, const char *impactname)
{
	int    ent;
	vec3_t start, end;

	ent = MSG_ReadEntity (cl.protocol_pext2);

	start[0] = MSG_ReadCoord (cl.protocolflags);
	start[1] = MSG_ReadCoord (cl.protocolflags);
	start[2] = MSG_ReadCoord (cl.protocolflags);

	end[0] = MSG_ReadCoord (cl.protocolflags);
	end[1] = MSG_ReadCoord (cl.protocolflags);
	end[2] = MSG_ReadCoord (cl.protocolflags);

	CL_UpdateBeam (m, trailname, impactname, ent, start, end);
}

static void CL_PlaySpikeRicochetSound (vec3_t pos)
{
	if (rand () % 5)
	{
		S_StartSound (-1, 0, cl_sfx_tink1, pos, 1, 1);
		return;
	}
	{
		const int rnd = rand () & 3;
		if (rnd == 1)
			S_StartSound (-1, 0, cl_sfx_ric1, pos, 1, 1);
		else if (rnd == 2)
			S_StartSound (-1, 0, cl_sfx_ric2, pos, 1, 1);
		else
			S_StartSound (-1, 0, cl_sfx_ric3, pos, 1, 1);
	}
}

static void CL_SpawnTEntSpike (vec3_t pos, qboolean super_spike)
{
	R_FluidFX_OnSpikeImpact (pos, super_spike ? 1 : 0);
	if (CVAR_TO_BOOL (new_particles))
		R_GpuParticles_SpikeImpact (pos, super_spike ? 1 : 0);
	else if (PScript_RunParticleEffectTypeString (pos, NULL, 1, super_spike ? "TE_SUPERSPIKE" : "TE_SPIKE"))
		R_RunParticleEffect (pos, vec3_origin, 0, super_spike ? 20 : 10);
	RT_Effects_TriggerEvent ("spike_impact", NULL, NULL, pos, NULL);
	CL_PlaySpikeRicochetSound (pos);
}

static void CL_SpawnTEntGunshot (vec3_t pos, int count)
{
	R_FluidFX_OnGunshot (pos, count);
	if (CVAR_TO_BOOL (new_particles))
		R_ParticleGunshot (pos, count);
	else if (PScript_RunParticleEffectTypeString (pos, NULL, count, "TE_GUNSHOT"))
		R_RunParticleEffect (pos, vec3_origin, 0, count);
	RT_Effects_TriggerEvent ("gunshot_impact", NULL, NULL, pos, NULL);
}

static void CL_SpawnTEntExplosion (vec3_t pos)
{
	R_FluidFX_OnExplosion (pos, 128.0f, 0);
	if (CVAR_TO_BOOL (new_particles) || PScript_RunParticleEffectTypeString (pos, NULL, 1, "TE_EXPLOSION"))
		R_ParticleExplosion (pos);
	RT_Effects_TriggerEvent ("rocket_explosion", "rocket", "progs/missile.mdl", pos, NULL);
	RT_Effects_TriggerEvent ("impact", "rocket", "progs/missile.mdl", pos, NULL);
	RT_Distortion_SpawnShockwave (pos, 210.0f, 0.54f, 1.85f);
	QR_Physics_RecordExplosion (pos, 220.0f);
	S_StartSound (-1, 0, cl_sfx_r_exp3, pos, 1, 1);
}

static void CL_SpawnTEntTarExplosion (vec3_t pos)
{
	R_FluidFX_OnExplosion (pos, 144.0f, 1);
	if (CVAR_TO_BOOL (new_particles) || PScript_RunParticleEffectTypeString (pos, NULL, 1, "TE_TAREXPLOSION"))
		R_BlobExplosion (pos);
	RT_Effects_TriggerEvent ("tar_explosion", NULL, NULL, pos, NULL);
	RT_Effects_TriggerEvent ("impact", NULL, NULL, pos, NULL);
	RT_Distortion_SpawnShockwave (pos, 238.0f, 0.62f, 1.85f);
	QR_Physics_RecordExplosion (pos, 240.0f);
	S_StartSound (-1, 0, cl_sfx_r_exp3, pos, 1, 1);
}

static void CL_SpawnTEntColorExplosion (vec3_t pos, int colorStart, int colorLength)
{
	dlight_t *dl;

	R_FluidFX_OnExplosion (pos, 128.0f, 0);
	if (CVAR_TO_BOOL (new_particles) ||
	    PScript_RunParticleEffectTypeString (pos, NULL, 1, va ("TE_EXPLOSION2_%i_%i", colorStart, colorLength)))
		R_ParticleExplosion2 (pos, colorStart, colorLength);
	RT_Distortion_SpawnShockwave (pos, 210.0f, 0.54f, 1.85f);
	QR_Physics_RecordExplosion (pos, 220.0f);
	dl = CL_AllocDlight (0);
	VectorCopy (pos, dl->origin);
	dl->radius = 350;
	dl->die = cl.time + 0.5;
	dl->decay = 300;
	S_StartSound (-1, 0, cl_sfx_r_exp3, pos, 1, 1);
}

static void CL_HandleWizSpikeImpact (vec3_t pos)
{
	vec3_t      delta, impact, normal;
	float       dist;
	RT_TrackAcidProjectile (pos);
	if (cls.signon != SIGNONS)
		return;
	VectorSubtract (pos, r_refdef.vieworg, delta);
	dist = VectorLength (delta);
	if (dist < 110.0f && CL_TraceLine (r_refdef.vieworg, pos, impact, normal, NULL) >= 0.99f)
	{
		RT_SplashAcidDropsPaced (1, 0.25f);
	}
}

/*
=================
CL_ParseTEnt
=================
*/
void CL_ParseTEnt (void)
{
	int    type;
	vec3_t pos;
	int    rnd;
	int    colorStart, colorLength;

	type = MSG_ReadByte ();
	switch (type)
	{
	case TE_WIZSPIKE: // spike hitting wall
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		R_FluidFX_OnProjectileImpact (pos, 0.45f, 1.10f);
		CL_HandleWizSpikeImpact (pos);
		if (PScript_RunParticleEffectTypeString (pos, NULL, 1, "TE_WIZSPIKE"))
			R_RunParticleEffect (pos, vec3_origin, 20, 30);
		RT_Effects_TriggerEvent ("plasma_impact", NULL, "progs/w_spike.mdl", pos, NULL);
		RT_Effects_TriggerEvent ("impact", NULL, "progs/w_spike.mdl", pos, NULL);
		S_StartSound (-1, 0, cl_sfx_wizhit, pos, 1, 1);
		break;

	case TE_KNIGHTSPIKE: // spike hitting wall
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		R_FluidFX_OnProjectileImpact (pos, 0.45f, 1.15f);
		if (PScript_RunParticleEffectTypeString (pos, NULL, 1, "TE_KNIGHTSPIKE"))
			R_RunParticleEffect (pos, vec3_origin, 226, 20);
		RT_Effects_TriggerEvent ("plasma_impact", NULL, "progs/k_spike.mdl", pos, NULL);
		RT_Effects_TriggerEvent ("impact", NULL, "progs/k_spike.mdl", pos, NULL);
		S_StartSound (-1, 0, cl_sfx_knighthit, pos, 1, 1);
		break;

	case TE_SPIKE: // spike hitting wall
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		CL_SpawnTEntSpike (pos, false);
		break;
	case TE_SUPERSPIKE: // super spike hitting wall
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		CL_SpawnTEntSpike (pos, true);
		break;

	case TE_GUNSHOT: // bullet hitting wall
		rnd = 20;
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		CL_SpawnTEntGunshot (pos, rnd);
		break;

	case TE_EXPLOSION: // rocket explosion
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		CL_SpawnTEntExplosion (pos);
		break;

	case TE_TAREXPLOSION: // tarbaby explosion
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		CL_SpawnTEntTarExplosion (pos);
		break;

	case TE_LIGHTNING1: // lightning bolts
		CL_ParseBeam (Mod_ForName ("progs/bolt.mdl", true), "TE_LIGHTNING1", "TE_LIGHTNING1_END");
		break;

	case TE_LIGHTNING2: // lightning bolts
		CL_ParseBeam (Mod_ForName ("progs/bolt2.mdl", true), "TE_LIGHTNING2", "TE_LIGHTNING2_END");
		break;

	case TE_LIGHTNING3: // lightning bolts
		CL_ParseBeam (Mod_ForName ("progs/bolt3.mdl", true), "TE_LIGHTNING3", "TE_LIGHTNING3_END");
		break;

		// PGM 01/21/97
	case TE_BEAM: // grappling hook beam
		CL_ParseBeam (Mod_ForName ("progs/beam.mdl", true), "TE_BEAM", "TE_BEAM_END");
		break;
		// PGM 01/21/97

	case TE_LAVASPLASH:
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		R_FluidFX_OnLavaSplash (pos);
		if (PScript_RunParticleEffectTypeString (pos, NULL, 1, "TE_LAVASPLASH"))
			R_LavaSplash (pos);
		RT_Distortion_SpawnShockwave (pos, 182.0f, 0.55f, 1.00f);
		break;

	case TE_TELEPORT:
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		if (PScript_RunParticleEffectTypeString (pos, NULL, 1, "TE_TELEPORT"))
			R_TeleportSplash (pos);
		RT_Distortion_SpawnVortex (pos, 84.0f, 0.80f, 1.45f);
		break;

	case TE_EXPLOSION2: // color mapped explosion
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);
		colorStart = MSG_ReadByte ();
		colorLength = MSG_ReadByte ();
		CL_SpawnTEntColorExplosion (pos, colorStart, colorLength);
		break;

	case TEDP_PARTICLERAIN:
	case TEDP_PARTICLESNOW:
	{
		vec3_t dir, pos2;
		int    cnt, colour;

		// min
		pos[0] = MSG_ReadCoord (cl.protocolflags);
		pos[1] = MSG_ReadCoord (cl.protocolflags);
		pos[2] = MSG_ReadCoord (cl.protocolflags);

		// max
		pos2[0] = MSG_ReadCoord (cl.protocolflags);
		pos2[1] = MSG_ReadCoord (cl.protocolflags);
		pos2[2] = MSG_ReadCoord (cl.protocolflags);

		// dir
		dir[0] = MSG_ReadCoord (cl.protocolflags);
		dir[1] = MSG_ReadCoord (cl.protocolflags);
		dir[2] = MSG_ReadCoord (cl.protocolflags);

		cnt = (unsigned short)MSG_ReadShort (); // count
		colour = MSG_ReadByte ();               // colour

		PScript_RunParticleWeather (pos, pos2, dir, cnt, colour, ((type == TEDP_PARTICLESNOW) ? "snow" : "rain"));
	}
	break;

	default:
		Sys_Error ("CL_ParseTEnt: bad type");
	}
}

/*
=================
CL_NewTempEntity
=================
*/
entity_t *CL_NewTempEntity (void)
{
	entity_t *ent;

	if (cl_numvisedicts == cl_maxvisedicts)
		return NULL;
	if (num_temp_entities == MAX_TEMP_ENTITIES)
		return NULL;
	ent = &cl_temp_entities[num_temp_entities];
	memset (ent, 0, sizeof (*ent));
	num_temp_entities++;
	cl_visedicts[cl_numvisedicts] = ent;
	cl_numvisedicts++;

	ent->netstate.scale = 16;
	ent->netstate.colormod[0] = ent->netstate.colormod[1] = ent->netstate.colormod[2] = 32;
	ent->netstate.colormap = 0;
	return ent;
}

/*
=================
CL_UpdateTEnts
=================
*/
static void RT_ApplyModernBeamStart (beam_t *b)
{
	if (CVAR_TO_INT32 (rt_viewm_pos) != 1 || chase_active.value != 0.0f)
		return;

	vec3_t                 fwd, right, up, cam_fru;
	const int              variant = RT_WEAPONS_ModelVariant (cl.viewent.model);
	const char            *mname = cl.viewent.model ? cl.viewent.model->name : NULL;
	const rt_weapon_pose_t pose = RT_WEAPONS_GetPose (mname, 1, variant);

	AngleVectors (cl.viewangles, fwd, right, up);
	b->start[2] += cl.stats[STAT_VIEWHEIGHT];
	if (RT_WeaponFX_GetActiveMuzzleLocal (cam_fru))
	{
		VectorMA (b->start, cam_fru[0], fwd, b->start);
		VectorMA (b->start, cam_fru[1], right, b->start);
		VectorMA (b->start, cam_fru[2], up, b->start);
	}
	else
	{
		VectorMA (b->start, 12.0f, fwd, b->start);
		VectorMA (b->start, pose.offset[1], right, b->start);
		VectorMA (b->start, pose.offset[2], up, b->start);
	}
	VectorMA (b->start, pose.muzzle_offset[0], fwd, b->start);
	VectorMA (b->start, pose.muzzle_offset[1], right, b->start);
	VectorMA (b->start, pose.muzzle_offset[2], up, b->start);
}

void CL_UpdateTEnts (void)
{
	int       i, j; // johnfitz -- use j instead of using i twice, so we don't corrupt memory
	beam_t   *b;
	vec3_t    dist, org;
	float     d;
	entity_t *ent;
	float     yaw, pitch;
	float     forward;

	num_temp_entities = 0;

	if (cl.paused)
		srand ((int)(cl.time * 1000)); // johnfitz -- freeze beams when paused

	// update lightning
	for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++)
	{
		if (!b->model || b->endtime < cl.time)
			continue;

		// if coming from the player, update the start position
		if (b->entity == cl.viewentity && cl.entities)
		{
			VectorCopy (cl.entities[cl.viewentity].origin, b->start);
			RT_ApplyModernBeamStart (b);
		}

		// calculate pitch and yaw
		VectorSubtract (b->end, b->start, dist);

		if (dist[1] == 0 && dist[0] == 0)
		{
			yaw = 0;
			if (dist[2] > 0)
				pitch = 90;
			else
				pitch = 270;
		}
		else
		{
			yaw = (int)(atan2 (dist[1], dist[0]) * 180 / M_PI);
			if (yaw < 0)
				yaw += 360;

			forward = sqrt (dist[0] * dist[0] + dist[1] * dist[1]);
			pitch = (int)(atan2 (dist[2], forward) * 180 / M_PI);
			if (pitch < 0)
				pitch += 360;
		}

		// add new entities for the lightning
		VectorCopy (b->start, org);
		d = VectorNormalize (dist);
		while (d > 0)
		{
			ent = CL_NewTempEntity ();
			if (!ent)
				return;
			VectorCopy (org, ent->origin);
			ent->model = b->model;
			ent->angles[0] = pitch;
			ent->angles[1] = yaw;
			ent->angles[2] = rand () % 360;

			// johnfitz -- use j instead of using i twice, so we don't corrupt memory
			for (j = 0; j < 3; j++)
				org[j] += dist[j] * 30;
			d -= 30;
		}
	}
}
