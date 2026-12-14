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

#include "quakedef.h"
#include "sv_gibs.h"
#include "qr_physics.h"
#include "qr_monster_rules.h"
#include "qr_qcvm_guard.h"
#include "r_pinned_nails.h"

cvar_t gibs_damage_vector = { "gibs_damage_vector", "1", CVAR_ARCHIVE };

#define SV_GIB_MARKS      64
#define SV_RAGDOLL_DMGS   32
#define SV_PELLET_ACCUMS  8
#define SV_GIB_DAMAGE_TTL 0.25f
#define SV_GIB_MARK_TTL   1.0f
#define SV_GIB_DIR_BLEND  0.55f
#define SV_GIB_JITTER     0.3f

typedef struct
{
	edict_t             *targ;
	double               time;
	qr_ragdoll_impulse_t impulse;
} sv_ragdoll_dmg_t;

typedef struct
{
	edict_t *targ;
	double   time;
	float    total_dmg;
	vec3_t   sum_pos;
	int      count;
} sv_pellet_accum_t;

typedef struct
{
	edict_t *ed;
	vec3_t   dir;
	float    damage;
	float    time;
	int      hide_gib;
} sv_gib_mark_t;

static sv_gib_mark_t sv_gib_marks[SV_GIB_MARKS];
static int           sv_gib_mark_count;

static qcvm_t      *sv_gib_vm;
static void        *sv_gib_progs;
static dfunction_t *sv_gib_fn_damage;
static dfunction_t *sv_gib_fn_killed;
static dfunction_t *sv_gib_fn_radius;
static dfunction_t *sv_gib_fn_throwgib;
static dfunction_t *sv_gib_fn_monster_throwgib;
static dfunction_t *sv_gib_fn_throwhead;
static dfunction_t *sv_gib_fn_startgib;
static dfunction_t *sv_gib_fn_accelgib;
static dfunction_t *sv_gib_fn_morph_die21;
static dfunction_t *sv_gib_fn_wrath_die15;
static dfunction_t *sv_gib_fn_beam;
static dfunction_t *sv_gib_fn_beamd;
static dfunction_t *sv_gib_fn_player_beam;
static dfunction_t *sv_gib_fn_clear_multi;
static dfunction_t *sv_gib_fn_apply_multi;
static dfunction_t *sv_gib_fn_trace_attack;
static dfunction_t *sv_gib_fn_fire_axe;
static dfunction_t *sv_gib_fn_grenade_touch;
static dfunction_t *sv_gib_fn_grenade_explode;
static int          sv_gib_bossflag_ofs = -1;
static int          sv_gib_gibhealth_ofs = -1;
static int          sv_gib_gibondeath_ofs = -1;
static int          sv_gib_super_damage_ofs = -1;

static sv_ragdoll_dmg_t  sv_ragdoll_dmgs[SV_RAGDOLL_DMGS];
static uint32_t          sv_ragdoll_dmg_cursor;
static sv_pellet_accum_t sv_pellet_accums[SV_PELLET_ACCUMS];

#define SV_CORPSE_VOLLEY_RAYS 24
typedef struct
{
	edict_t *attacker;
	double   time;
	int      count;
	vec3_t   end_pos[SV_CORPSE_VOLLEY_RAYS];
	float    dmg[SV_CORPSE_VOLLEY_RAYS];
} sv_corpse_volley_t;
static sv_corpse_volley_t sv_corpse_volley;

static qboolean sv_gib_spawn_pending;
static qboolean sv_gib_suppress_pending;
static edict_t *sv_suppress_gibs_owner;
static double   sv_suppress_gibs_time = -1.0;
static edict_t *sv_dropped_weapons_owner;
static double   sv_dropped_weapons_time = -1.0;
static edict_t *sv_last_killed_ent;
static double   sv_last_killed_time = -1.0;
static float    sv_last_killed_z_min;
static float    sv_last_killed_z_max;
static int      sv_last_killed_allow_gib;
static qboolean sv_gib_damage_valid;
static vec3_t   sv_gib_damage_dir;
static float    sv_gib_damage_amount;
static float    sv_gib_damage_time;

#define SV_GROAN_SUPPRESS_SLOTS 32
typedef struct
{
	edict_t *ed;
	double   time;
} sv_groan_suppress_t;
static sv_groan_suppress_t sv_groan_suppress[SV_GROAN_SUPPRESS_SLOTS];
static uint32_t            sv_groan_suppress_cursor;

static void SV_Gibs_ClearDeathGroanSuppress (void)
{
	for (int i = 0; i < SV_GROAN_SUPPRESS_SLOTS; i++)
		sv_groan_suppress[i] = (sv_groan_suppress_t){0};
	sv_groan_suppress_cursor = 0u;
}

static void SV_Gibs_MarkSuppressDeathGroan (edict_t *ed)
{
	if (ed == NULL)
		return;
	for (int i = 0; i < SV_GROAN_SUPPRESS_SLOTS; i++)
	{
		if (sv_groan_suppress[i].ed == ed)
		{
			sv_groan_suppress[i].time = qcvm->time;
			return;
		}
	}
	sv_groan_suppress_t *slot = &sv_groan_suppress[sv_groan_suppress_cursor % SV_GROAN_SUPPRESS_SLOTS];
	sv_groan_suppress_cursor++;
	slot->ed = ed;
	slot->time = qcvm->time;
}

static void SV_Gibs_MarkClear (sv_gib_mark_t *mark)
{
	if (mark->ed != NULL)
	{
		mark->ed = NULL;
		sv_gib_mark_count--;
	}
}

static void SV_Gibs_FindFunctions (void)
{
	int i;

	sv_gib_vm = qcvm;
	sv_gib_progs = qcvm->progs;

	sv_gib_fn_damage = ED_FindFunction ("T_Damage");
	sv_gib_fn_killed = ED_FindFunction ("Killed");
	sv_gib_fn_radius = ED_FindFunction ("T_RadiusDamage");
	sv_gib_fn_throwgib = ED_FindFunction ("ThrowGib");
	sv_gib_fn_monster_throwgib = ED_FindFunction ("monster_ThrowGib");
	sv_gib_fn_throwhead = ED_FindFunction ("ThrowHead");
	sv_gib_fn_startgib = ED_FindFunction ("StartGib");
	sv_gib_fn_accelgib = ED_FindFunction ("AccelerateGib");
	sv_gib_fn_morph_die21 = ED_FindFunction ("morph_die21");
	sv_gib_fn_wrath_die15 = ED_FindFunction ("wrath_die15");
	sv_gib_fn_beam = ED_FindFunction ("LightningDamage");
	sv_gib_fn_beamd = ED_FindFunction ("T_BeamDamage");
	sv_gib_fn_player_beam = ED_FindFunction ("PlayerLightningDamage");
	sv_gib_fn_clear_multi = ED_FindFunction ("ClearMultiDamage");
	sv_gib_fn_apply_multi = ED_FindFunction ("ApplyMultiDamage");
	sv_gib_fn_trace_attack = ED_FindFunction ("TraceAttack");
	sv_gib_fn_fire_axe = ED_FindFunction ("W_FireAxe");
	sv_gib_fn_grenade_touch = ED_FindFunction ("GrenadeTouch");
	sv_gib_fn_grenade_explode = ED_FindFunction ("GrenadeExplode");
	sv_gib_bossflag_ofs = ED_FindFieldOffset ("bossflag");
	sv_gib_gibhealth_ofs = ED_FindFieldOffset ("gibhealth");
	sv_gib_gibondeath_ofs = ED_FindFieldOffset ("gibondeath");
	sv_gib_super_damage_ofs = ED_FindFieldOffset ("super_damage_finished");

	sv_gib_spawn_pending = false;
	sv_gib_suppress_pending = false;
	sv_suppress_gibs_owner = NULL;
	sv_suppress_gibs_time = -1.0;
	sv_dropped_weapons_owner = NULL;
	sv_dropped_weapons_time = -1.0;
	sv_last_killed_ent = NULL;
	sv_last_killed_time = -1.0;
	sv_last_killed_z_min = 0.0f;
	sv_last_killed_z_max = 0.0f;
	sv_last_killed_allow_gib = 0;
	sv_gib_damage_valid = false;
	SV_Gibs_ClearDeathGroanSuppress ();
	for (i = 0; i < SV_RAGDOLL_DMGS; i++)
		sv_ragdoll_dmgs[i] = (sv_ragdoll_dmg_t){0};
	sv_ragdoll_dmg_cursor = 0u;
	for (i = 0; i < SV_PELLET_ACCUMS; i++)
		sv_pellet_accums[i] = (sv_pellet_accum_t){0};

	for (i = 0; i < SV_GIB_MARKS; i++)
		sv_gib_marks[i].ed = NULL;

	sv_gib_mark_count = 0;
}

static int SV_Ragdoll_StrContainsCI (const char *hay, const char *needle)
{
	if (!hay || !needle || !needle[0])
		return 0;
	const size_t nlen = strlen (needle);
	for (const char *p = hay; *p != '\0'; p++)
	{
		size_t k = 0;
		while (k < nlen && tolower ((unsigned char)p[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

static int SV_Ragdoll_IsExplosiveDamage (edict_t *inflictor, dfunction_t *caller)
{
	edict_t    *world = EDICT_NUM (0);
	const char *inf_cls = "";
	const char *inf_mdl = "";

	if (caller == sv_gib_fn_radius)
		return 1;
	if (inflictor == NULL || inflictor == world)
		return 0;

	if (inflictor->v.classname)
		inf_cls = PR_GetString (inflictor->v.classname);
	if (inflictor->v.model)
		inf_mdl = PR_GetString (inflictor->v.model);

	if (SV_Ragdoll_StrContainsCI (inf_cls, "grenade") || SV_Ragdoll_StrContainsCI (inf_cls, "rocket"))
		return 1;
	if (SV_Ragdoll_StrContainsCI (inf_cls, "missile") &&
	    (SV_Ragdoll_StrContainsCI (inf_mdl, "missile.mdl") || SV_Ragdoll_StrContainsCI (inf_mdl, "rocket") ||
	     SV_Ragdoll_StrContainsCI (inf_mdl, "grenade") || SV_Ragdoll_StrContainsCI (inf_mdl, "lavaball")))
		return 1;
	return 0;
}

static int SV_Ragdoll_HasQuadDamage (edict_t *attacker)
{
	edict_t *world = EDICT_NUM (0);

	if (attacker == NULL || attacker == world || attacker->free)
		return 0;
	if (((int)attacker->v.items & IT_QUAD) != 0)
		return 1;
	if (sv_gib_super_damage_ofs >= 0)
	{
		const eval_t *sd = GetEdictFieldValue (attacker, sv_gib_super_damage_ofs);
		if (sd != NULL && sd->_float > (float)qcvm->time)
			return 1;
	}
	return 0;
}

static int SV_Ragdoll_IsRocketInflictor (const char *inf_cls, const char *inf_mdl)
{
	if (SV_Ragdoll_StrContainsCI (inf_cls, "rocket"))
		return 1;
	if (!SV_Ragdoll_StrContainsCI (inf_cls, "missile"))
		return 0;
	return SV_Ragdoll_StrContainsCI (inf_mdl, "missile.mdl") || SV_Ragdoll_StrContainsCI (inf_mdl, "rocket");
}

static int SV_Ragdoll_IsMiscExplosiveInflictor (const char *inf_cls, const char *inf_mdl)
{
	return SV_Ragdoll_StrContainsCI (inf_cls, "explobox") || SV_Ragdoll_StrContainsCI (inf_cls, "prox") ||
	       SV_Ragdoll_StrContainsCI (inf_cls, "teledeath") || SV_Ragdoll_StrContainsCI (inf_mdl, "lavaball");
}

static int SV_Ragdoll_ClassifyInflictor (const edict_t *inflictor, const dfunction_t *caller, int is_explosion)
{
	const char *inf_cls = inflictor->v.classname ? PR_GetString (inflictor->v.classname) : "";
	const char *inf_mdl = inflictor->v.model ? PR_GetString (inflictor->v.model) : "";

	if (SV_Ragdoll_StrContainsCI (inf_cls, "grenade") || SV_Ragdoll_StrContainsCI (inf_mdl, "grenade"))
		return QR_WEAPON_GRENADE;
	if (SV_Ragdoll_IsRocketInflictor (inf_cls, inf_mdl))
		return QR_WEAPON_ROCKET;
	if (is_explosion || caller == sv_gib_fn_radius || SV_Ragdoll_IsMiscExplosiveInflictor (inf_cls, inf_mdl))
		return QR_WEAPON_MOD_EXPLOSIVE;
	if (SV_Ragdoll_StrContainsCI (inf_cls, "s_spike") || SV_Ragdoll_StrContainsCI (inf_mdl, "s_spike"))
		return QR_WEAPON_SUPER_NAILGUN;
	if (SV_Ragdoll_StrContainsCI (inf_cls, "spike") || SV_Ragdoll_StrContainsCI (inf_cls, "nail") ||
	    SV_Ragdoll_StrContainsCI (inf_mdl, "spike"))
		return QR_WEAPON_NAILGUN;
	return QR_WEAPON_MOD_NONEXPLOSIVE;
}

static int SV_Ragdoll_ClassifyClientWeapon (int w)
{
	switch (w)
	{
	case IT_SUPER_SHOTGUN:
		return QR_WEAPON_SUPER_SHOTGUN;
	case IT_SHOTGUN:
		return QR_WEAPON_SHOTGUN;
	case IT_SUPER_NAILGUN:
		return QR_WEAPON_SUPER_NAILGUN;
	case IT_NAILGUN:
		return QR_WEAPON_NAILGUN;
	case IT_GRENADE_LAUNCHER:
		return QR_WEAPON_GRENADE;
	case IT_ROCKET_LAUNCHER:
		return QR_WEAPON_ROCKET;
	case IT_LIGHTNING:
	case IT_SUPER_LIGHTNING:
		return QR_WEAPON_LIGHTNING;
	case IT_AXE:
	case RIT_AXE:
		return QR_WEAPON_AXE;
	default:
		return QR_WEAPON_UNKNOWN;
	}
}

static int SV_Ragdoll_ClassifyWeapon (edict_t *inflictor, edict_t *attacker, dfunction_t *caller, int is_explosion)
{
	edict_t *world = EDICT_NUM (0);

	if (caller != NULL && (caller == sv_gib_fn_beam || caller == sv_gib_fn_beamd || caller == sv_gib_fn_player_beam))
		return QR_WEAPON_LIGHTNING;

	if (inflictor != NULL && inflictor != world && inflictor != attacker)
		return SV_Ragdoll_ClassifyInflictor (inflictor, caller, is_explosion);

	if (attacker != NULL && attacker != world && ((int)attacker->v.flags & FL_CLIENT) != 0)
	{
		const int client_wpn = SV_Ragdoll_ClassifyClientWeapon ((int)attacker->v.weapon);
		if (client_wpn != QR_WEAPON_UNKNOWN)
			return client_wpn;
	}

	return is_explosion ? QR_WEAPON_MOD_EXPLOSIVE : QR_WEAPON_MOD_NONEXPLOSIVE;
}

static int SV_Ragdoll_ResolveClientAimHit (const edict_t *targ, const edict_t *attacker,
                                           const vec3_t targ_center, vec3_t out_pos)
{
	vec3_t eye, fwd, right, up, bmin, bmax, delta;
	float  tmin = 0.0f, tmax = 8192.0f;

	VectorAdd (attacker->v.origin, attacker->v.view_ofs, eye);
	AngleVectors (((edict_t *)attacker)->v.v_angle, fwd, right, up);
	VectorAdd (targ->v.origin, targ->v.mins, bmin);
	VectorAdd (targ->v.origin, targ->v.maxs, bmax);

	for (int a = 0; a < 3; a++)
	{
		if (fabsf (fwd[a]) < 1e-5f)
		{
			if (eye[a] < bmin[a] - 8.0f || eye[a] > bmax[a] + 8.0f)
				tmin = tmax + 1.0f;
		}
		else
		{
			const float inv = 1.0f / fwd[a];
			float       t0 = (bmin[a] - eye[a]) * inv;
			float       t1 = (bmax[a] - eye[a]) * inv;
			if (t0 > t1)
			{
				const float tmp = t0;
				t0 = t1;
				t1 = tmp;
			}
			if (t0 > tmin)
				tmin = t0;
			if (t1 < tmax)
				tmax = t1;
		}
	}

	float t_hit = tmin;
	if (tmin > tmax || tmax <= 0.0f)
	{
		VectorSubtract (targ_center, eye, delta);
		t_hit = DotProduct (delta, fwd);
	}
	else if (t_hit <= 2.0f)
	{
		t_hit = 0.5f * (fmaxf (tmin, 0.0f) + tmax);
	}
	if (t_hit <= 0.5f)
		return 0;

	for (int a = 0; a < 3; a++)
	{
		const float p = eye[a] + fwd[a] * t_hit;
		out_pos[a] = CLAMP (bmin[a], p, bmax[a]);
	}
	return 1;
}

static void SV_Gibs_ClearPelletAccums (void)
{
	for (int i = 0; i < SV_PELLET_ACCUMS; i++)
		sv_pellet_accums[i] = (sv_pellet_accum_t){0};
	sv_corpse_volley = (sv_corpse_volley_t){0};
}

static int SV_Ragdoll_IsMonsterEdict (const edict_t *targ, const edict_t *world)
{
	return (targ != NULL && targ != world && !targ->free && ((int)targ->v.flags & FL_MONSTER) != 0) ? 1 : 0;
}

static void SV_Ragdoll_RecordCorpseVolleyRay (edict_t *self_ed, float dmg)
{
	edict_t *world = EDICT_NUM (0);

	if (self_ed == NULL || self_ed == world || self_ed->free || ((int)self_ed->v.flags & FL_CLIENT) == 0 ||
	    !QR_PhysicsCore_HasActiveRagdolls ())
		return;

	if (sv_corpse_volley.attacker != self_ed || fabs (qcvm->time - sv_corpse_volley.time) > 0.05)
	{
		sv_corpse_volley = (sv_corpse_volley_t){0};
		sv_corpse_volley.attacker = self_ed;
	}
	sv_corpse_volley.time = qcvm->time;
	if (sv_corpse_volley.count < SV_CORPSE_VOLLEY_RAYS)
	{
		const int k = sv_corpse_volley.count++;
		VectorCopy (pr_global_struct->trace_endpos, sv_corpse_volley.end_pos[k]);
		sv_corpse_volley.dmg[k] = dmg;
	}
}

static void SV_Ragdoll_ForwardPendingKillTrace (edict_t *targ, float dmg)
{
	const float *raw_dir = &((const float *)qcvm->globals)[OFS_PARM1];
	vec3_t       dir = {raw_dir[0], raw_dir[1], raw_dir[2]};
	const float  len2 = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];

	if (len2 > 1e-6f)
	{
		const float inv_len = 1.0f / sqrtf (len2);
		dir[0] *= inv_len;
		dir[1] *= inv_len;
		dir[2] *= inv_len;
	}
	QR_Physics_AccumulatePendingKillImpulse (NUM_FOR_EDICT (targ), dmg, pr_global_struct->trace_endpos, dir, 0, 1);
}

static sv_pellet_accum_t *SV_Ragdoll_FindPelletSlot (edict_t *targ)
{
	sv_pellet_accum_t *slot = NULL;

	for (int i = 0; i < SV_PELLET_ACCUMS; i++)
	{
		if (sv_pellet_accums[i].targ == targ && fabs (qcvm->time - sv_pellet_accums[i].time) <= 0.02)
			return &sv_pellet_accums[i];
	}
	for (int i = 0; i < SV_PELLET_ACCUMS; i++)
	{
		if (sv_pellet_accums[i].targ == NULL || fabs (qcvm->time - sv_pellet_accums[i].time) > 0.02)
		{
			slot = &sv_pellet_accums[i];
			break;
		}
	}
	if (slot == NULL)
		slot = &sv_pellet_accums[0];
	*slot = (sv_pellet_accum_t){0};
	slot->targ = targ;
	return slot;
}

static void SV_Ragdoll_AccumulateTraceAttack (void)
{
	if (pr_global_struct == NULL)
		return;
	edict_t    *world = EDICT_NUM (0);
	edict_t    *targ = PROG_TO_EDICT (pr_global_struct->trace_ent);
	const float dmg = ((float *)qcvm->globals)[OFS_PARM0];
	if (dmg <= 0.0f)
		return;

	const int is_monster = SV_Ragdoll_IsMonsterEdict (targ, world);
	if (!is_monster || targ->v.takedamage == 0.0f)
	{
		SV_Ragdoll_RecordCorpseVolleyRay (PROG_TO_EDICT (pr_global_struct->self), dmg);
		if (!is_monster)
			return;
	}
	if (targ == sv_last_killed_ent && fabs (qcvm->time - sv_last_killed_time) <= 0.02 && targ->v.takedamage == 0.0f)
	{
		SV_Ragdoll_ForwardPendingKillTrace (targ, dmg);
		return;
	}

	sv_pellet_accum_t *slot = SV_Ragdoll_FindPelletSlot (targ);
	slot->time = qcvm->time;
	slot->total_dmg += dmg;
	slot->count++;
	for (int a = 0; a < 3; a++)
		slot->sum_pos[a] += pr_global_struct->trace_endpos[a] * dmg;
}

static int SV_Ragdoll_ConsumePelletHitPos (const edict_t *targ, const vec3_t bmin, const vec3_t bmax, vec3_t out_pos)
{
	for (int i = 0; i < SV_PELLET_ACCUMS; i++)
	{
		sv_pellet_accum_t *slot = &sv_pellet_accums[i];
		if (slot->targ != targ || slot->count <= 0 || slot->total_dmg <= 1e-4f ||
		    fabs (qcvm->time - slot->time) > 0.02)
			continue;
		for (int a = 0; a < 3; a++)
		{
			const float p = slot->sum_pos[a] / slot->total_dmg;
			out_pos[a] = CLAMP (bmin[a], p, bmax[a]);
		}
		*slot = (sv_pellet_accum_t){0};
		return 1;
	}
	return 0;
}

typedef struct
{
	vec3_t bmin;
	vec3_t bmax;
	vec3_t attacker_eye;
	vec3_t targ_center;
} sv_shot_ctx_t;

static void SV_Ragdoll_GetAttackerEye (const edict_t *attacker, const edict_t *world, const vec3_t targ_center,
                                       vec3_t out_eye)
{
	if (attacker == NULL || attacker == world)
	{
		VectorCopy (targ_center, out_eye);
		return;
	}
	if (((int)attacker->v.flags & FL_CLIENT) != 0)
	{
		VectorAdd (attacker->v.origin, attacker->v.view_ofs, out_eye);
	}
	else
	{
		VectorCopy (attacker->v.origin, out_eye);
	}
}

static void SV_Ragdoll_ResolveProjDelta (const edict_t *inflictor, const sv_shot_ctx_t *ctx,
                                         qr_ragdoll_impulse_t *out_imp, vec3_t out_delta)
{
	vec3_t proj_vel;

	for (int a = 0; a < 3; a++)
		out_imp->hit_pos_qu[a] = CLAMP (ctx->bmin[a], inflictor->v.origin[a], ctx->bmax[a]);
	VectorCopy (inflictor->v.velocity, proj_vel);
	if (VectorLength (proj_vel) > 10.0f)
	{
		VectorCopy (proj_vel, out_delta);
		return;
	}
	VectorSubtract (out_imp->hit_pos_qu, inflictor->v.origin, out_delta);
	if (VectorLength (out_delta) <= 0.1f)
	{
		VectorSubtract (ctx->targ_center, ctx->attacker_eye, out_delta);
	}
}

static void SV_Ragdoll_ResolveTraceDelta (edict_t *targ, edict_t *attacker, const sv_shot_ctx_t *ctx,
                                          qr_ragdoll_impulse_t *out_imp, vec3_t out_delta)
{
	edict_t *world = EDICT_NUM (0);

	if (SV_Ragdoll_ConsumePelletHitPos (targ, ctx->bmin, ctx->bmax, out_imp->hit_pos_qu))
	{
		(void)0;
	}
	else if (pr_global_struct != NULL && PROG_TO_EDICT (pr_global_struct->trace_ent) == targ)
	{
		for (int a = 0; a < 3; a++)
			out_imp->hit_pos_qu[a] = CLAMP (ctx->bmin[a], pr_global_struct->trace_endpos[a], ctx->bmax[a]);
	}
	else if (attacker != NULL && attacker != world && ((int)attacker->v.flags & FL_CLIENT) != 0 &&
	         SV_Ragdoll_ResolveClientAimHit (targ, attacker, ctx->targ_center, out_imp->hit_pos_qu))
	{
		(void)0;
	}
	else
	{
		VectorCopy (ctx->targ_center, out_imp->hit_pos_qu);
	}

	VectorSubtract (out_imp->hit_pos_qu, ctx->attacker_eye, out_delta);
	if (VectorLength (out_delta) <= 0.1f)
	{
		VectorSubtract (ctx->targ_center, ctx->attacker_eye, out_delta);
	}
}

static void SV_Ragdoll_ResolveShotImpact (edict_t *targ, edict_t *inflictor, edict_t *attacker, dfunction_t *caller,
                                          const vec3_t targ_center, qr_ragdoll_impulse_t *out_imp)
{
	edict_t      *world = EDICT_NUM (0);
	const int     is_splash = (caller == sv_gib_fn_radius) ? 1 : 0;
	const int     is_proj = (!is_splash && inflictor != NULL && inflictor != world && inflictor != attacker) ? 1 : 0;
	sv_shot_ctx_t ctx = {0};
	vec3_t        delta;

	VectorAdd (targ->v.origin, targ->v.mins, ctx.bmin);
	VectorAdd (targ->v.origin, targ->v.maxs, ctx.bmax);
	VectorCopy (targ_center, ctx.targ_center);
	SV_Ragdoll_GetAttackerEye (attacker, world, targ_center, ctx.attacker_eye);

	out_imp->is_direct_hit = is_splash ? 0 : 1;

	if (is_proj)
	{
		SV_Ragdoll_ResolveProjDelta (inflictor, &ctx, out_imp, delta);
	}
	else if (is_splash)
	{
		if (inflictor != NULL && inflictor != world)
			VectorCopy (inflictor->v.origin, out_imp->hit_pos_qu);
		else
			VectorCopy (targ_center, out_imp->hit_pos_qu);
		VectorSubtract (targ_center, out_imp->hit_pos_qu, delta);
	}
	else
	{
		SV_Ragdoll_ResolveTraceDelta (targ, attacker, &ctx, out_imp, delta);
	}

	if (VectorLength (delta) > 0.1f)
	{
		VectorNormalize (delta);
		VectorCopy (delta, out_imp->hit_dir);
	}
	else
	{
		out_imp->hit_dir[0] = 1.0f;
		out_imp->hit_dir[1] = 0.0f;
		out_imp->hit_dir[2] = 0.0f;
	}
}

static uint32_t SV_Ragdoll_BuildCutSeed (edict_t *targ, const vec3_t hit_pos_qu)
{
	uint32_t seed = (uint32_t)NUM_FOR_EDICT (targ) * 747796405u;

	seed ^= (uint32_t)(qcvm->time * 1000.0) * 2891336453u;
	seed ^= (uint32_t)(int)lrintf (hit_pos_qu[0] * 16.0f) * 277803737u;
	seed ^= (uint32_t)(int)lrintf (hit_pos_qu[1] * 16.0f) * 1597334677u;
	seed ^= (uint32_t)(int)lrintf (hit_pos_qu[2] * 16.0f) * 3812015801u;
	return seed ? seed : 1u;
}

static int SV_Ragdoll_TryOverwriteKillNail (sv_ragdoll_dmg_t *prev, const edict_t *targ,
                                            const qr_ragdoll_impulse_t *cur_imp, float damage)
{
	if (cur_imp->weapon_class != QR_WEAPON_SUPER_NAILGUN || !cur_imp->is_direct_hit || cur_imp->is_explosion ||
	    targ->v.health <= 0.0f || targ->v.health > damage)
		return 0;

	VectorCopy (cur_imp->hit_pos_qu, prev->impulse.hit_pos_qu);
	VectorCopy (cur_imp->hit_dir, prev->impulse.hit_dir);
	prev->impulse.weapon_class = QR_WEAPON_SUPER_NAILGUN;
	prev->impulse.is_direct_hit = 1;
	prev->impulse.is_explosion = 0;
	prev->impulse.has_quad |= cur_imp->has_quad;
	prev->impulse.damage = prev->impulse.damage + damage;
	prev->impulse.cut_seed = cur_imp->cut_seed;
	prev->impulse.has_impulse = 1;
	prev->time = qcvm->time;
	return 1;
}

static void SV_Ragdoll_MergeRecentDamage (sv_ragdoll_dmg_t *prev, const edict_t *targ,
                                          const qr_ragdoll_impulse_t *cur_imp, float damage)
{
	if (SV_Ragdoll_TryOverwriteKillNail (prev, targ, cur_imp, damage))
		return;

	const float prev_dmg = prev->impulse.damage;
	const float w0 = fmaxf (prev_dmg, 0.0f);
	const float w1 = fmaxf (damage, 0.0f);
	const float wsum = w0 + w1;
	if (wsum > 1e-4f)
	{
		vec3_t avg_dir;
		for (int a = 0; a < 3; a++)
		{
			prev->impulse.hit_pos_qu[a] = (prev->impulse.hit_pos_qu[a] * w0 + cur_imp->hit_pos_qu[a] * w1) / wsum;
			avg_dir[a] = prev->impulse.hit_dir[a] * w0 + cur_imp->hit_dir[a] * w1;
		}
		if (VectorLength (avg_dir) > 1e-4f)
		{
			VectorNormalize (avg_dir);
			VectorCopy (avg_dir, prev->impulse.hit_dir);
		}
	}
	else if (damage >= prev_dmg)
	{
		VectorCopy (cur_imp->hit_dir, prev->impulse.hit_dir);
	}
	prev->impulse.damage = prev_dmg + damage;
	prev->impulse.is_explosion |= cur_imp->is_explosion;
	prev->impulse.is_direct_hit |= cur_imp->is_direct_hit;
	prev->impulse.has_quad |= cur_imp->has_quad;
	if (prev->impulse.weapon_class == QR_WEAPON_UNKNOWN || cur_imp->is_explosion || damage > prev_dmg)
		prev->impulse.weapon_class = cur_imp->weapon_class;
	prev->impulse.cut_seed ^= cur_imp->cut_seed;
	if (prev->impulse.cut_seed == 0u)
		prev->impulse.cut_seed = 1u;
	prev->impulse.has_impulse = 1;
	prev->time = qcvm->time;
}

static void SV_Ragdoll_RecordTargetDamage (edict_t *targ, edict_t *inflictor, edict_t *attacker,
                                           dfunction_t *caller, float damage)
{
	vec3_t               targ_center;
	qr_ragdoll_impulse_t cur_imp = {0};
	sv_ragdoll_dmg_t    *prev;
	sv_ragdoll_dmg_t    *slot;

	for (int a = 0; a < 3; a++)
		targ_center[a] = targ->v.origin[a] + 0.5f * (targ->v.mins[a] + targ->v.maxs[a]);

	cur_imp.has_impulse = 1;
	cur_imp.damage = damage;
	cur_imp.is_explosion = SV_Ragdoll_IsExplosiveDamage (inflictor, caller);
	cur_imp.weapon_class = SV_Ragdoll_ClassifyWeapon (inflictor, attacker, caller, cur_imp.is_explosion);
	cur_imp.has_quad = SV_Ragdoll_HasQuadDamage (attacker);
	SV_Ragdoll_ResolveShotImpact (targ, inflictor, attacker, caller, targ_center, &cur_imp);
	cur_imp.cut_seed = SV_Ragdoll_BuildCutSeed (targ, cur_imp.hit_pos_qu);

	if (targ == sv_last_killed_ent && fabs (qcvm->time - sv_last_killed_time) <= 0.02)
	{
		QR_Physics_AccumulatePendingKillImpulse (NUM_FOR_EDICT (targ), damage, cur_imp.hit_pos_qu,
		                                          cur_imp.hit_dir, cur_imp.is_explosion, cur_imp.is_direct_hit);
	}

	prev = NULL;
	for (int i = 0; i < SV_RAGDOLL_DMGS; i++)
	{
		if (sv_ragdoll_dmgs[i].targ == targ && fabs (qcvm->time - sv_ragdoll_dmgs[i].time) <= 0.02)
		{
			prev = &sv_ragdoll_dmgs[i];
			break;
		}
	}
	if (prev != NULL)
	{
		SV_Ragdoll_MergeRecentDamage (prev, targ, &cur_imp, damage);
		return;
	}

	slot = &sv_ragdoll_dmgs[sv_ragdoll_dmg_cursor % SV_RAGDOLL_DMGS];
	sv_ragdoll_dmg_cursor++;
	slot->targ = targ;
	slot->time = qcvm->time;
	slot->impulse = cur_imp;
}

static int SV_Ragdoll_ReadGlobalInt (int ofs)
{
	int                  val = 0;
	const unsigned char *src = (const unsigned char *)&qcvm->globals[ofs];
	unsigned char       *dst = (unsigned char *)&val;

	for (size_t i = 0; i < sizeof (val); i++)
		dst[i] = src[i];
	return val;
}

static edict_t *SV_Gibs_ParmEdict (int ofs)
{
	return PROG_TO_EDICT (SV_Ragdoll_ReadGlobalInt (ofs));
}

static qr_ragdoll_impulse_t SV_Ragdoll_CollectRecentImpulse (edict_t *targ)
{
	qr_ragdoll_impulse_t imp = {0};
	double               best_time = -1.0;

	for (int i = 0; i < SV_RAGDOLL_DMGS; i++)
	{
		if (sv_ragdoll_dmgs[i].targ == targ && (qcvm->time - sv_ragdoll_dmgs[i].time) <= 0.35 &&
		    sv_ragdoll_dmgs[i].time >= best_time)
		{
			best_time = sv_ragdoll_dmgs[i].time;
			imp = sv_ragdoll_dmgs[i].impulse;
		}
	}
	return imp;
}

static int SV_WouldMonsterGib (const edict_t *targ, const char *mdl, const char *classname)
{
	int   has_gd = 0, has_gh = 0;
	float gd_val = 0.0f, gh_val = 0.0f;

	if (sv_gib_gibondeath_ofs >= 0)
	{
		const eval_t *gd = GetEdictFieldValue ((edict_t *)targ, sv_gib_gibondeath_ofs);
		if (gd != NULL)
		{
			has_gd = 1;
			gd_val = gd->_float;
		}
	}
	if (sv_gib_gibhealth_ofs >= 0)
	{
		const eval_t *gh = GetEdictFieldValue ((edict_t *)targ, sv_gib_gibhealth_ofs);
		if (gh != NULL)
		{
			has_gh = 1;
			gh_val = gh->_float;
		}
	}
	return QR_Monster_EvalGibThreshold (targ->v.health, has_gd, gd_val, has_gh, gh_val, mdl, classname);
}

static int SV_Ragdoll_IsBossEntity (edict_t *targ, const char *mdl, const char *classname)
{
	int has_boss = 0;

	if (sv_gib_bossflag_ofs >= 0)
	{
		const eval_t *val = GetEdictFieldValue (targ, sv_gib_bossflag_ofs);
		has_boss = (val != NULL && val->_float != 0.0f) ? 1 : 0;
	}
	return QR_Monster_IsExcludedBoss (mdl, classname, has_boss);
}

static int SV_Ragdoll_IsDelayedExplodeMonster (const char *mdl, const char *classname)
{
	if (SV_Ragdoll_StrContainsCI (classname, "super_wrath") || SV_Ragdoll_StrContainsCI (mdl, "s_wrath"))
		return 0;
	if (classname != NULL && q_strcasecmp (classname, "monster_wrath") == 0)
		return 1;
	return (mdl != NULL &&
	        (q_strcasecmp (mdl, "wrath.mdl") == 0 || SV_Ragdoll_StrContainsCI (mdl, "/wrath.mdl")))
	           ? 1
	           : 0;
}

static int SV_IsNativeMd5Model (const qmodel_t *mod)
{
	if (mod == NULL || mod->extradata == NULL || mod->qr_rig == NULL)
		return 0;
	return (((const aliashdr_t *)mod->extradata)->poseverttype == PV_MD5 && mod->qr_rig->is_native_md5 != 0) ? 1 : 0;
}

static const qr_dismember_preset_t *SV_LookupClassicPreset (const qmodel_t *mod)
{
	if (mod == NULL || SV_IsNativeMd5Model (mod))
		return NULL;
	return QR_DismemberPresets_Find (mod->name, mod->qr_topology_hash);
}

static qr_monster_tier_t SV_ResolveEffectiveTier (const char *mdl, const char *classname,
                                                  const qr_dismember_preset_t *preset, int *out_nogib)
{
	if (out_nogib != NULL)
		*out_nogib = 0;
	if (preset != NULL)
	{
		if (preset->tier_override == QR_TIER_OVR_NOGIB)
		{
			if (out_nogib != NULL)
				*out_nogib = 1;
			return QR_MONSTER_TIER_MEDIUM;
		}
		if (preset->tier_override == QR_TIER_OVR_LARGE)
			return QR_MONSTER_TIER_LARGE;
		if (preset->tier_override == QR_TIER_OVR_NORMAL)
			return QR_MONSTER_TIER_MEDIUM;
	}
	return QR_Monster_GetTier (mdl, classname, NULL);
}

static void SV_ClampOverkillToIntactDeath (edict_t *targ)
{
	if (targ->v.health < -1.0f)
		targ->v.health = -1.0f;
	if (sv_gib_gibondeath_ofs >= 0)
	{
		eval_t *gd = GetEdictFieldValue (targ, sv_gib_gibondeath_ofs);
		if (gd != NULL)
			gd->_float = 0.0f;
	}
}

static int SV_Ragdoll_TryHandleDismember (edict_t *targ, const char *mdl, const char *classname, qr_ragdoll_impulse_t *imp)
{
	qmodel_t *mod = SV_ModelForIndex ((int)targ->v.modelindex);
	if (mod == NULL || mod->type != mod_alias || mod->extradata == NULL || !QR_Physics_IsDismemberEnabled ())
		return 0;
	if (imp == NULL || imp->allow_gib == 0)
		return 0;

	const int                    native_md5 = SV_IsNativeMd5Model (mod);
	const qr_dismember_preset_t *preset = SV_LookupClassicPreset (mod);
	int                          nogib = 0;
	(void)SV_ResolveEffectiveTier (mdl, classname, preset, &nogib);

	if (SV_Ragdoll_IsBossEntity (targ, mdl, classname) || nogib)
		return 0;
	if (((const aliashdr_t *)mod->extradata)->poseverttype == PV_MD5 && !native_md5)
		return 0;
	if (QR_MeshCut_CountNonTorsoParts (mod->qr_rig, preset) <= 0)
		return 0;

	imp->dismember_zone = QR_DISMEMBER_FULL;

	const int spawned = QR_Physics_RecordServerDismember (
	    NUM_FOR_EDICT (targ), mod, (int)targ->v.frame, (int)targ->v.skin, targ->v.origin, targ->v.angles, imp);
	Con_DPrintf ("QR dismember: cls=%s wpn=%d dmg=%.1f chunks=%d\n", classname ? classname : "", imp->weapon_class,
	             imp->damage, spawned);

	if (spawned <= 0)
		return 0;

	sv_suppress_gibs_owner = targ;
	sv_suppress_gibs_time = qcvm->time;
	return 1;
}

static const char *SV_Ragdoll_PrString (string_t s)
{
	return s ? PR_GetString (s) : "";
}

static int SV_Ragdoll_CountKillNonTorso (const qmodel_t *mod, const qr_dismember_preset_t *preset)
{
	if (mod == NULL || mod->type != mod_alias || mod->extradata == NULL)
		return 0;
	const aliashdr_t *hdr = (const aliashdr_t *)mod->extradata;
	if (hdr->poseverttype == PV_MD5 && !SV_IsNativeMd5Model (mod))
		return 0;
	return QR_MeshCut_CountNonTorsoParts (mod->qr_rig, preset);
}

static void SV_Ragdoll_HandleDelayedExplodeKill (edict_t *targ, const qmodel_t *mod,
                                                 const qr_ragdoll_impulse_t *imp, int nogib, int total_non_torso)
{
	if ((nogib || !QR_Physics_IsDismemberEnabled () || total_non_torso <= 0) && mod != NULL &&
	    mod->qr_rig != NULL && QR_Physics_IsRagdollEnabled ())
		QR_Physics_RecordServerKill (NUM_FOR_EDICT (targ), imp);
}

static void SV_Ragdoll_ExecuteKillDismember (edict_t *targ, const char *classname,
                                             const qr_kill_dismember_query_t *kd_query, qr_ragdoll_impulse_t *io_imp)
{
	qr_kill_dismember_plan_t plan = QR_Monster_ResolveKillDismember (kd_query);

	io_imp->allow_gib = plan.allow_gib;
	sv_last_killed_allow_gib = plan.allow_gib;

	Con_DPrintf ("QR killed: ent=%d cls=%s hp=%.1f wpn=%d dmg=%.1f allow=%d mode=%d sev=%d clamp=%d\n",
	             NUM_FOR_EDICT (targ), classname, targ->v.health, io_imp->weapon_class, io_imp->damage, plan.allow_gib,
	             plan.mode, plan.sever_count, plan.clamp_overkill);

	if (plan.clamp_overkill)
		SV_ClampOverkillToIntactDeath (targ);
	if (QR_Monster_ShouldSuppressDeathGroan (plan.mode, plan.sever_count))
		SV_Gibs_MarkSuppressDeathGroan (targ);
	if (plan.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL && plan.sever_count > 0)
	{
		io_imp->sever_count = plan.sever_count;
		io_imp->sever_limb = 1;
	}

	QR_Physics_RecordServerKill (NUM_FOR_EDICT (targ), io_imp);
}

static void SV_Ragdoll_OnKilled (void)
{
	edict_t *world = EDICT_NUM (0);
	edict_t *targ = SV_Gibs_ParmEdict (OFS_PARM0);

	if (targ == NULL || targ == world || targ->free || ((int)targ->v.flags & FL_MONSTER) == 0)
		return;

	const char *mdl = SV_Ragdoll_PrString (targ->v.model);
	const char *classname = SV_Ragdoll_PrString (targ->v.classname);
	if (SV_Ragdoll_IsBossEntity (targ, mdl, classname))
		return;

	sv_last_killed_ent = targ;
	sv_last_killed_time = qcvm->time;
	sv_last_killed_z_min = targ->v.origin[2] + targ->v.mins[2];
	sv_last_killed_z_max = targ->v.origin[2] + targ->v.maxs[2];
	sv_last_killed_allow_gib = 0;

	qr_ragdoll_impulse_t         imp = SV_Ragdoll_CollectRecentImpulse (targ);
	qmodel_t                    *mod = SV_ModelForIndex ((int)targ->v.modelindex);
	const qr_dismember_preset_t *preset = SV_LookupClassicPreset (mod);
	int                          nogib = 0;
	const int                    eff_tier = SV_ResolveEffectiveTier (mdl, classname, preset, &nogib);
	const int                    is_large = (!nogib && eff_tier == QR_MONSTER_TIER_LARGE) ? 1 : 0;
	const int                    total_non_torso = SV_Ragdoll_CountKillNonTorso (mod, preset);

	imp.allow_gib = 0;
	imp.sever_count = 0;
	imp.sever_limb = 0;
	imp.dismember_zone = QR_DISMEMBER_FULL;

	if (SV_Ragdoll_IsDelayedExplodeMonster (mdl, classname))
	{
		SV_Ragdoll_HandleDelayedExplodeKill (targ, mod, &imp, nogib, total_non_torso);
		return;
	}

	const qr_kill_dismember_query_t kd_query = {
		.allow_gib = SV_WouldMonsterGib (targ, mdl, classname),
		.nogib = nogib,
		.dismember_enabled = QR_Physics_IsDismemberEnabled (),
		.ragdoll_enabled = QR_Physics_IsRagdollEnabled (),
		.has_rig = (mod != NULL && mod->qr_rig != NULL) ? 1 : 0,
		.is_large = is_large,
		.weapon_class = imp.weapon_class,
		.damage = imp.damage,
		.cut_seed = imp.cut_seed,
		.has_quad = imp.has_quad,
		.total_non_torso_parts = total_non_torso,
	};
	SV_Ragdoll_ExecuteKillDismember (targ, classname, &kd_query, &imp);
}

static qboolean SV_Gibs_IsAcidDamageSource (const edict_t *inflictor, const edict_t *attacker)
{
	const edict_t *world = EDICT_NUM (0);
	const char    *inf_cn = (inflictor != NULL && inflictor != world) ? PR_GetString (inflictor->v.classname) : "";
	const char    *inf_mdl = (inflictor != NULL && inflictor != world) ? PR_GetString (inflictor->v.model) : "";
	const char    *att_cn = (attacker != NULL && attacker != world) ? PR_GetString (attacker->v.classname) : "";

	if (strstr (inf_cn, "wiz") != NULL || strstr (inf_cn, "acid") != NULL)
		return true;
	if (strstr (inf_mdl, "w_spike") != NULL || strstr (inf_mdl, "acid") != NULL)
		return true;
	return strstr (att_cn, "wizard") != NULL && inflictor != attacker;
}

static void SV_Gibs_NotifyPlayerDamage (edict_t *targ, const edict_t *inflictor, const edict_t *attacker)
{
	float dmg_amt;
	int   kind;

	if (cls.state != ca_connected || !sv.active || NUM_FOR_EDICT (targ) != cl.viewentity)
		return;

	dmg_amt = ((float *)qcvm->globals)[OFS_PARM0 + 9];
	kind = SV_Gibs_IsAcidDamageSource (inflictor, attacker)
	           ? RT_SCREEN_LIQUID_DMG_ACID
	           : RT_SCREEN_LIQUID_DMG_NONE;
	RT_NotifyLocalPlayerDamage (kind, dmg_amt);
}

static void SV_Gibs_CaptureDamage (dfunction_t *caller)
{
	edict_t *world = EDICT_NUM (0);
	edict_t *targ = SV_Gibs_ParmEdict (OFS_PARM0);
	edict_t *inflictor = SV_Gibs_ParmEdict (OFS_PARM0 + 3);
	edict_t *attacker = SV_Gibs_ParmEdict (OFS_PARM0 + 6);
	float    damage = ((float *)qcvm->globals)[OFS_PARM0 + 9];
	vec3_t   from, dir;

	if (targ == NULL || targ == world)
		return;

	SV_Ragdoll_RecordTargetDamage (targ, inflictor, attacker, caller, damage);

	if (caller == sv_gib_fn_beam || caller == sv_gib_fn_beamd || !CVAR_TO_BOOL (gibs_damage_vector))
		return;

	SV_Gibs_NotifyPlayerDamage (targ, inflictor, attacker);

	if (inflictor != NULL && inflictor != world)
		VectorCopy (inflictor->v.origin, from);
	else if (attacker != NULL && attacker != world)
		VectorCopy (attacker->v.origin, from);
	else
		return;

	VectorSubtract (targ->v.origin, from, dir);

	if (VectorLength (dir) < 1.0f)
		return;

	VectorNormalize (dir);
	VectorCopy (dir, sv_gib_damage_dir);
	sv_gib_damage_amount = ((float *)qcvm->globals)[OFS_PARM0 + 9];
	sv_gib_damage_valid = true;
	sv_gib_damage_time = qcvm->time;
}

static void SV_Gibs_MarkHidden (edict_t *ed)
{
	int free_idx = 0;

	if (ed == NULL || ed == EDICT_NUM (0))
		return;
	for (int i = 0; i < SV_GIB_MARKS; i++)
	{
		if (sv_gib_marks[i].ed == NULL)
		{
			free_idx = i;
			sv_gib_mark_count++;
			break;
		}
	}
	sv_gib_marks[free_idx].ed = ed;
	sv_gib_marks[free_idx].hide_gib = 1;
	sv_gib_marks[free_idx].time = qcvm->time;
}

static void SV_Gibs_Mark (edict_t *ed)
{
	int i;

	if (ed == NULL || ed == EDICT_NUM (0))
		return;
	if (!CVAR_TO_BOOL (gibs_damage_vector) || !sv_gib_damage_valid)
		return;
	if (qcvm->time - sv_gib_damage_time > SV_GIB_DAMAGE_TTL)
		return;

	for (i = 0; i < SV_GIB_MARKS; i++)
	{
		if (sv_gib_marks[i].ed == NULL)
		{
			sv_gib_marks[i].ed = ed;
			sv_gib_marks[i].hide_gib = 0;
			VectorCopy (sv_gib_damage_dir, sv_gib_marks[i].dir);
			sv_gib_marks[i].damage = sv_gib_damage_amount;
			sv_gib_marks[i].time = qcvm->time;
			sv_gib_mark_count++;
			return;
		}
	}

	i = 0;
	VectorCopy (sv_gib_damage_dir, sv_gib_marks[i].dir);
	sv_gib_marks[i].damage = sv_gib_damage_amount;
	sv_gib_marks[i].time = qcvm->time;
	sv_gib_marks[i].hide_gib = 0;
	sv_gib_marks[i].ed = ed;
}

static int SV_Gibs_IsSpawnGibFunction (dfunction_t *fn)
{
	return fn != NULL && (fn == sv_gib_fn_throwgib || fn == sv_gib_fn_monster_throwgib ||
	                      fn == sv_gib_fn_startgib || fn == sv_gib_fn_accelgib);
}

static void SV_Gibs_FillDelayedExplodeImpulse (edict_t *self_ed, qr_ragdoll_impulse_t *imp)
{
	imp->has_impulse = 1;
	imp->is_explosion = 1;
	imp->allow_gib = 1;
	imp->weapon_class = QR_WEAPON_MOD_EXPLOSIVE;
	imp->damage = fmaxf (imp->damage, 100.0f);
	for (int a = 0; a < 3; a++)
		imp->hit_pos_qu[a] = self_ed->v.origin[a] + 0.5f * (self_ed->v.mins[a] + self_ed->v.maxs[a]);
	if (imp->cut_seed == 0u)
	{
		uint32_t seed = (uint32_t)NUM_FOR_EDICT (self_ed) * 747796405u;
		seed ^= (uint32_t)(qcvm->time * 1000.0) * 2891336453u;
		imp->cut_seed = seed ? seed : 1u;
	}
}

static qboolean SV_Gibs_IsDelayedExplodeSelf (const edict_t *self_ed, const dfunction_t *caller, const char *mdl,
                                              const char *classname)
{
	if (self_ed->v.health > 0.0f)
		return false;
	if (sv_gib_fn_wrath_die15 != NULL)
		return (caller == sv_gib_fn_wrath_die15) ? true : false;
	return SV_Ragdoll_IsDelayedExplodeMonster (mdl, classname) ? true : false;
}

static void SV_Gibs_TryPreGibDismember (edict_t *self_ed, dfunction_t *caller, qboolean suppress)
{
	if (self_ed == NULL || self_ed == EDICT_NUM (0) || ((int)self_ed->v.flags & FL_MONSTER) == 0 || suppress)
		return;

	const char    *mdl = SV_Ragdoll_PrString (self_ed->v.model);
	const char    *classname = SV_Ragdoll_PrString (self_ed->v.classname);
	const qboolean recent_kill =
	    (self_ed == sv_last_killed_ent && fabs (qcvm->time - sv_last_killed_time) <= 0.05) ? true : false;
	const qboolean recent_kill_gib = (recent_kill && sv_last_killed_allow_gib != 0) ? true : false;
	const qboolean wrath_delayed_explode = SV_Gibs_IsDelayedExplodeSelf (self_ed, caller, mdl, classname);
	if (!recent_kill_gib && !wrath_delayed_explode)
		return;

	qr_ragdoll_impulse_t imp = SV_Ragdoll_CollectRecentImpulse (self_ed);
	if (wrath_delayed_explode)
		SV_Gibs_FillDelayedExplodeImpulse (self_ed, &imp);
	imp.allow_gib = 1;
	imp.dismember_zone = QR_DISMEMBER_FULL;
	SV_Ragdoll_TryHandleDismember (self_ed, mdl, classname, &imp);
}

static void SV_Gibs_TryDropWeaponOnThrowHead (edict_t *self_ed)
{
	if (self_ed == NULL || self_ed == EDICT_NUM (0) || ((int)self_ed->v.flags & FL_MONSTER) == 0)
		return;
	if (self_ed == sv_dropped_weapons_owner && fabs (qcvm->time - sv_dropped_weapons_time) <= 0.05)
		return;
	if (!QR_Physics_IsRagdollEnabled () && !QR_Physics_IsDismemberEnabled ())
		return;

	const char *mdl = SV_Ragdoll_PrString (self_ed->v.model);
	const char *classname = SV_Ragdoll_PrString (self_ed->v.classname);
	qmodel_t   *mod = SV_ModelForIndex ((int)self_ed->v.modelindex);
	if (SV_Ragdoll_IsBossEntity (self_ed, mdl, classname) || mod == NULL)
		return;

	qr_ragdoll_impulse_t imp = SV_Ragdoll_CollectRecentImpulse (self_ed);
	if (self_ed->v.health <= 0.0f && SV_Ragdoll_IsDelayedExplodeMonster (mdl, classname))
		SV_Gibs_FillDelayedExplodeImpulse (self_ed, &imp);
	QR_Physics_RecordServerWeaponDrop (NUM_FOR_EDICT (self_ed), mod, (int)self_ed->v.frame,
	                                   (int)self_ed->v.skin, self_ed->v.origin, self_ed->v.angles, &imp);
	sv_dropped_weapons_owner = self_ed;
	sv_dropped_weapons_time = qcvm->time;
}

static void SV_Gibs_HandleThrowCall (dfunction_t *callee, dfunction_t *caller)
{
	sv_gib_spawn_pending = true;
	sv_gib_suppress_pending = false;
	if (pr_global_struct == NULL)
		return;

	edict_t       *self_ed = PROG_TO_EDICT (pr_global_struct->self);
	const qboolean suppress = (self_ed != NULL && self_ed == sv_suppress_gibs_owner &&
	                           fabs (qcvm->time - sv_suppress_gibs_time) <= 0.05)
	                              ? true
	                              : false;
	SV_Gibs_TryPreGibDismember (self_ed, caller, suppress);

	if (self_ed != NULL && self_ed != EDICT_NUM (0))
		QR_Physics_CancelServerKill (NUM_FOR_EDICT (self_ed));
	if (callee == sv_gib_fn_throwhead || callee == sv_gib_fn_monster_throwgib)
	{
		if (suppress)
		{
			self_ed->alpha = ENTALPHA_ZERO;
			self_ed->v.effects = (float)((int)self_ed->v.effects & ~(EF_GIB | EF_ZOMGIB));
			SV_Gibs_MarkHidden (self_ed);
		}
		else
		{
			if (callee == sv_gib_fn_throwhead)
				SV_Gibs_TryDropWeaponOnThrowHead (self_ed);
			SV_Gibs_Mark (self_ed);
		}
	}
	else if (suppress)
		sv_gib_suppress_pending = true;
}

static int SV_Gibs_AccumulateVolleyHits (const vec3_t eye, int *out_target_ent, vec3_t out_hit_pos_sum,
                                         float *out_hit_dmg_sum)
{
	int target_ent = -1;
	int hit_cnt = 0;

	for (int k = 0; k < sv_corpse_volley.count; k++)
	{
		int   r_ent = -1;
		float hit_pos[3] = {0.0f, 0.0f, 0.0f};
		if (!QR_PhysicsCore_RaycastRagdolls (eye, sv_corpse_volley.end_pos[k], &r_ent, hit_pos))
			continue;
		if (target_ent < 0)
			target_ent = r_ent;
		if (r_ent == target_ent)
		{
			const float w = fmaxf (sv_corpse_volley.dmg[k], 1.0f);
			*out_hit_dmg_sum += w;
			for (int a = 0; a < 3; a++)
				out_hit_pos_sum[a] += hit_pos[a] * w;
			hit_cnt++;
		}
	}
	*out_target_ent = target_ent;
	return hit_cnt;
}

static void SV_Gibs_HandleApplyMulti (dfunction_t *caller)
{
	if (sv_corpse_volley.count > 0 && sv_corpse_volley.attacker != NULL && !sv_corpse_volley.attacker->free &&
	    fabs (qcvm->time - sv_corpse_volley.time) <= 0.05 && QR_PhysicsCore_HasActiveRagdolls ())
	{
		edict_t *atk = sv_corpse_volley.attacker;
		vec3_t   eye;
		VectorAdd (atk->v.origin, atk->v.view_ofs, eye);

		int       target_ent = -1;
		float     hit_dmg_sum = 0.0f;
		vec3_t    hit_pos_sum = {0.0f, 0.0f, 0.0f};
		const int hit_cnt = SV_Gibs_AccumulateVolleyHits (eye, &target_ent, hit_pos_sum, &hit_dmg_sum);
		if (hit_cnt > 0 && hit_dmg_sum > 0.0f)
		{
			vec3_t avg_hit, ray_dir, ray_end;
			for (int a = 0; a < 3; a++)
				avg_hit[a] = hit_pos_sum[a] / hit_dmg_sum;
			VectorSubtract (avg_hit, eye, ray_dir);
			const float dlen = VectorLength (ray_dir);
			if (dlen > 0.1f)
			{
				VectorScale (ray_dir, 1.0f / dlen, ray_dir);
				VectorMA (avg_hit, 24.0f, ray_dir, ray_end);
			}
			else
			{
				VectorCopy (avg_hit, ray_end);
			}
			const int      has_quad = SV_Ragdoll_HasQuadDamage (atk);
			const int      wpn = SV_Ragdoll_ClassifyWeapon (atk, atk, caller, 0);
			const float    eff_dmg = hit_dmg_sum * (has_quad ? 4.0f : 1.0f);
			const uint32_t seed =
			    (uint32_t)(target_ent * 747796405u) ^ (uint32_t)(qcvm->time * 1000.0) * 2891336453u;
			const qr_physics_direct_ray_desc_t rdesc = {
				.start_qu = {eye[0], eye[1], eye[2]},
				.end_qu = {ray_end[0], ray_end[1], ray_end[2]},
				.radius_qu = 1.5f,
				.ignore_entnum = -1,
				.weapon_class = wpn,
				.damage = eff_dmg,
				.has_quad = has_quad,
				.cut_seed = seed ? seed : 1u,
				.suppress_auto_nail_pin = 0,
			};
			(void)QR_Physics_RecordDirectHitRayEx (&rdesc, NULL);
		}
	}
	sv_corpse_volley = (sv_corpse_volley_t){0};
}

static void SV_Gibs_HandleFireAxe (void)
{
	edict_t *world = EDICT_NUM (0);
	edict_t *self_ed = (pr_global_struct != NULL) ? PROG_TO_EDICT (pr_global_struct->self) : NULL;

	if (self_ed == NULL || self_ed == world || self_ed->free || ((int)self_ed->v.flags & FL_CLIENT) == 0 ||
	    !QR_PhysicsCore_HasActiveRagdolls ())
		return;

	vec3_t eye, fwd, end;
	VectorAdd (self_ed->v.origin, self_ed->v.view_ofs, eye);
	AngleVectors (self_ed->v.v_angle, fwd, NULL, NULL);
	VectorMA (eye, 68.0f, fwd, end);
	const trace_t tr = SV_Move (eye, vec3_origin, vec3_origin, end, MOVE_NORMAL, self_ed);
	if (tr.ent != NULL && tr.ent != world && !tr.ent->free && tr.ent->v.takedamage != 0.0f)
		return;

	const int      has_quad = SV_Ragdoll_HasQuadDamage (self_ed);
	const float    eff_dmg = 20.0f * (has_quad ? 4.0f : 1.0f);
	const uint32_t seed =
	    (uint32_t)(qcvm->time * 1000.0) * 2891336453u ^ (uint32_t)(int)lrintf (tr.endpos[0] * 17.0f);
	const qr_physics_direct_ray_desc_t rdesc = {
		.start_qu = {eye[0], eye[1], eye[2]},
		.end_qu = {tr.endpos[0], tr.endpos[1], tr.endpos[2]},
		.radius_qu = 4.0f,
		.ignore_entnum = NUM_FOR_EDICT (self_ed),
		.weapon_class = QR_WEAPON_AXE,
		.damage = eff_dmg,
		.has_quad = has_quad,
		.cut_seed = seed ? seed : 1u,
		.suppress_auto_nail_pin = 0,
	};
	(void)QR_Physics_RecordDirectHitRayEx (&rdesc, NULL);
}

static void SV_Gibs_HandleRadius (void)
{
	edict_t    *world = EDICT_NUM (0);
	edict_t    *inflictor = SV_Gibs_ParmEdict (OFS_PARM0);
	edict_t    *attacker = SV_Gibs_ParmEdict (OFS_PARM0 + 3);
	const float damage = ((const float *)qcvm->globals)[OFS_PARM0 + 6];

	if (inflictor == NULL || inflictor == world || damage <= 0.0f)
		return;

	const int wpn = SV_Ragdoll_ClassifyWeapon (inflictor, attacker, sv_gib_fn_radius, 1);
	const int has_quad = SV_Ragdoll_HasQuadDamage (attacker);
	QR_Physics_RecordServerExplosionHint (inflictor->v.origin, damage, wpn, has_quad);
}

static int SV_Gibs_FireBeamClientRay (edict_t *from, qr_physics_direct_ray_desc_t *rdesc, const vec3_t p2)
{
	edict_t *world = EDICT_NUM (0);

	if (from == NULL || from == world || from->free || ((int)from->v.flags & FL_CLIENT) == 0)
		return 0;

	vec3_t eye, fwd, aim_end;
	VectorAdd (from->v.origin, from->v.view_ofs, eye);
	AngleVectors (from->v.v_angle, fwd, NULL, NULL);
	VectorMA (eye, 600.0f, fwd, aim_end);
	const trace_t clip_tr = SV_Move (eye, vec3_origin, vec3_origin, aim_end, MOVE_NORMAL, from);
	VectorCopy (eye, rdesc->start_qu);
	VectorCopy (clip_tr.endpos, rdesc->end_qu);
	if (QR_Physics_RecordDirectHitRayEx (rdesc, NULL))
		return 1;

	vec3_t chest = {from->v.origin[0], from->v.origin[1], from->v.origin[2] + 16.0f};
	VectorCopy (chest, rdesc->start_qu);
	VectorCopy (p2, rdesc->end_qu);
	return QR_Physics_RecordDirectHitRayEx (rdesc, NULL);
}

static void SV_Gibs_HandleBeam (void)
{
	if (!QR_PhysicsCore_HasActiveRagdolls ())
		return;

	const float *p1 = &((const float *)qcvm->globals)[OFS_PARM0];
	const float *p2 = &((const float *)qcvm->globals)[OFS_PARM0 + 3];
	edict_t     *from = SV_Gibs_ParmEdict (OFS_PARM0 + 6);
	const float  damage = ((const float *)qcvm->globals)[OFS_PARM0 + 9];
	if (damage <= 0.0f)
		return;

	const int      has_quad = SV_Ragdoll_HasQuadDamage (from);
	const float    eff_dmg = damage * (has_quad ? 4.0f : 1.0f);
	const uint32_t seed = (uint32_t)(qcvm->time * 1000.0) * 2891336453u ^ (uint32_t)(int)lrintf (p2[0] * 13.0f);
	qr_physics_direct_ray_desc_t rdesc = {
		.radius_qu = 5.0f,
		.ignore_entnum = -1,
		.weapon_class = QR_WEAPON_LIGHTNING,
		.damage = eff_dmg,
		.has_quad = has_quad,
		.cut_seed = seed ? seed : 1u,
		.suppress_auto_nail_pin = 0,
	};
	if (SV_Gibs_FireBeamClientRay (from, &rdesc, p2))
		return;

	VectorCopy (p1, rdesc.start_qu);
	VectorCopy (p2, rdesc.end_qu);
	(void)QR_Physics_RecordDirectHitRayEx (&rdesc, NULL);
}

void SV_Gibs_OnCall (dfunction_t *callee, dfunction_t *caller)
{
	if (qcvm != &sv.qcvm)
		return;

	if (sv_gib_vm != qcvm || sv_gib_progs != qcvm->progs)
		SV_Gibs_FindFunctions ();

	if (callee == sv_gib_fn_throwhead || SV_Gibs_IsSpawnGibFunction (callee))
		SV_Gibs_HandleThrowCall (callee, caller);
	else if (callee == sv_gib_fn_killed)
		SV_Ragdoll_OnKilled ();
	else if (callee == sv_gib_fn_clear_multi)
		SV_Gibs_ClearPelletAccums ();
	else if (callee == sv_gib_fn_apply_multi)
		SV_Gibs_HandleApplyMulti (caller);
	else if (callee == sv_gib_fn_trace_attack)
		SV_Ragdoll_AccumulateTraceAttack ();
	else if (callee == sv_gib_fn_fire_axe)
		SV_Gibs_HandleFireAxe ();
	else if (callee == sv_gib_fn_radius)
		SV_Gibs_HandleRadius ();
	else if (callee == sv_gib_fn_beam || callee == sv_gib_fn_player_beam)
		SV_Gibs_HandleBeam ();
	else if (callee == sv_gib_fn_damage)
		SV_Gibs_CaptureDamage (caller);
}

void SV_Gibs_OnSpawn (edict_t *ed)
{
	if (qcvm == &sv.qcvm && SV_Gibs_IsSpawnGibFunction (qcvm->xfunction) &&
	    pr_global_struct != NULL && sv_suppress_gibs_owner != NULL &&
	    PROG_TO_EDICT (pr_global_struct->self) == sv_suppress_gibs_owner &&
	    fabs (qcvm->time - sv_suppress_gibs_time) <= 0.05)
	{
		sv_gib_spawn_pending = false;
		sv_gib_suppress_pending = false;
		SV_Gibs_MarkHidden (ed);
		return;
	}

	if (!sv_gib_spawn_pending)
		return;

	sv_gib_spawn_pending = false;
	if (sv_gib_suppress_pending)
	{
		sv_gib_suppress_pending = false;
		SV_Gibs_MarkHidden (ed);
		return;
	}

	SV_Gibs_Mark (ed);
}

int SV_Gibs_ShouldBlockRemove (edict_t *ed)
{
	if (qcvm != &sv.qcvm || ed == NULL || ed == EDICT_NUM (0) || ed->free || !QR_Physics_IsRagdollEnabled ())
		return 0;
	const qboolean wrath_suppressed =
	    (sv_gib_fn_wrath_die15 != NULL && qcvm->xfunction == sv_gib_fn_wrath_die15 &&
	     ed == sv_suppress_gibs_owner && fabs (qcvm->time - sv_suppress_gibs_time) <= 0.05)
	        ? true
	        : false;
	if ((sv_gib_fn_morph_die21 != NULL && qcvm->xfunction == sv_gib_fn_morph_die21) || wrath_suppressed)
	{
		ed->v.solid = SOLID_NOT;
		ed->v.think = 0;
		ed->v.nextthink = -1.0f;
		return 1;
	}
	return 0;
}

static int SV_Gibs_IsEligibleDeathSound (const edict_t *ed, int channel, const char *sample)
{
	if (qcvm != &sv.qcvm || ed == NULL || ed == EDICT_NUM (0) || ed->free)
		return 0;
	if (((int)ed->v.flags & FL_MONSTER) == 0 || ed->v.health > 0.0f || channel != 2) /* CHAN_VOICE */
		return 0;
	if (sample != NULL && (strstr (sample, "udeath") != NULL || strstr (sample, "z_gib") != NULL ||
	                       strstr (sample, "gib") != NULL))
		return 0;
	return 1;
}

int SV_Gibs_ShouldSuppressSound (const edict_t *ed, int channel, const char *sample)
{
	if (!SV_Gibs_IsEligibleDeathSound (ed, channel, sample))
		return 0;

	for (int i = 0; i < SV_GROAN_SUPPRESS_SLOTS; i++)
	{
		if (sv_groan_suppress[i].ed == ed && qcvm->time >= sv_groan_suppress[i].time - 0.01 &&
		    (qcvm->time - sv_groan_suppress[i].time) <= 0.35)
		{
			sv_groan_suppress[i].ed = NULL;
			return 1;
		}
	}
	return 0;
}

void SV_Gibs_Apply (edict_t *ent)
{
	int i;

	if (sv_gib_mark_count <= 0)
		return;

	for (i = 0; i < SV_GIB_MARKS; i++)
	{
		sv_gib_mark_t *mark = &sv_gib_marks[i];
		float          speed;
		vec3_t         qcdir, dir;

		if (mark->ed != ent)
			continue;

		const int hide_gib = mark->hide_gib;
		SV_Gibs_MarkClear (mark);

		if (hide_gib)
		{
			ent->alpha = ENTALPHA_ZERO;
			ent->v.effects = (float)((int)ent->v.effects & ~(EF_GIB | EF_ZOMGIB));
			return;
		}

		if (!CVAR_TO_BOOL (gibs_damage_vector))
			return;
		if (qcvm->time - mark->time > SV_GIB_MARK_TTL)
			return;

		{
			const char *mdl = ent->v.model ? PR_GetString (ent->v.model) : "";

			if (!strstr (mdl, "gib") && !strstr (mdl, "h_") && !strstr (mdl, "head"))
				return;
		}

		speed = VectorLength (ent->v.velocity);
		if (speed < 120.0f)
			speed = CLAMP (40.0f, mark->damage * 3.0f, 600.0f);
		if (speed < 1.0f)
			return;

		VectorCopy (ent->v.velocity, qcdir);
		VectorNormalize (qcdir);

		VectorScale (mark->dir, SV_GIB_DIR_BLEND, dir);
		VectorMA (dir, 1.0f - SV_GIB_DIR_BLEND, qcdir, dir);

		dir[0] += ((rand () % 2001) / 1000.0f - 1.0f) * SV_GIB_JITTER;
		dir[1] += ((rand () % 2001) / 1000.0f - 1.0f) * SV_GIB_JITTER;
		dir[2] += ((rand () % 2001) / 1000.0f - 1.0f) * SV_GIB_JITTER;

		if (VectorLength (dir) < 0.01f)
			return;

		VectorNormalize (dir);
		VectorScale (dir, speed * (0.85f + (rand () % 301) / 1000.0f), ent->v.velocity);
		return;
	}
}

void SV_Gibs_OnNewMap (void)
{
	int i;

	sv_gib_spawn_pending = false;
	sv_gib_suppress_pending = false;
	sv_suppress_gibs_owner = NULL;
	sv_suppress_gibs_time = -1.0;
	sv_dropped_weapons_owner = NULL;
	sv_dropped_weapons_time = -1.0;
	sv_last_killed_ent = NULL;
	sv_last_killed_time = -1.0;
	sv_last_killed_z_min = 0.0f;
	sv_last_killed_z_max = 0.0f;
	sv_last_killed_allow_gib = 0;
	sv_gib_damage_valid = false;
	SV_Gibs_ClearDeathGroanSuppress ();
	for (i = 0; i < SV_RAGDOLL_DMGS; i++)
		sv_ragdoll_dmgs[i] = (sv_ragdoll_dmg_t){0};
	sv_ragdoll_dmg_cursor = 0u;
	SV_Gibs_ClearPelletAccums ();

	for (i = 0; i < SV_GIB_MARKS; i++)
		sv_gib_marks[i].ed = NULL;

	sv_gib_mark_count = 0;
}

static int SV_Gibs_FindPrecachedModel (const char *name, const char **out_cached)
{
	if (name == NULL || !name[0])
		return 0;

	for (int i = 1; i < MAX_MODELS && sv.model_precache[i] != NULL; i++)
	{
		if (!strcmp (sv.model_precache[i], name))
		{
			if (out_cached != NULL)
				*out_cached = sv.model_precache[i];
			return i;
		}
	}
	return 0;
}

static int SV_Gibs_FindPrecachedSound (const char *name)
{
	if (name == NULL || !name[0])
		return 0;

	for (int i = 1; i < MAX_SOUNDS && sv.sound_precache[i] != NULL; i++)
	{
		if (!strcmp (sv.sound_precache[i], name))
			return i;
	}
	return 0;
}

static int SV_Gibs_FindMonsterHeadPrecache (const char *monster_mdl, const char **out_cached)
{
	typedef struct
	{
		const char *key;
		const char *head;
	} sv_head_map_t;

	static const sv_head_map_t kHeadMap[] = {
		{"hknight", "progs/h_hellkn.mdl"},
		{"knight", "progs/h_knight.mdl"},
		{"soldier", "progs/h_guard.mdl"},
		{"enforcer", "progs/h_mega.mdl"},
		{"ogre", "progs/h_ogre.mdl"},
		{"shambler", "progs/h_shams.mdl"},
		{"demon", "progs/h_demon.mdl"},
		{"wizard", "progs/h_wizard.mdl"},
		{"dog", "progs/h_dog.mdl"},
		{"zombie", "progs/h_zombie.mdl"},
		{"shalrath", "progs/h_shal.mdl"},
		{"tarbaby", "progs/h_tar.mdl"},
		{"fish", "progs/h_fish.mdl"},
	};

	if (monster_mdl == NULL)
		return 0;

	for (size_t i = 0; i < countof (kHeadMap); i++)
	{
		if (strstr (monster_mdl, kHeadMap[i].key) != NULL)
			return SV_Gibs_FindPrecachedModel (kHeadMap[i].head, out_cached);
	}
	return 0;
}

static int SV_Gibs_HasEdictRoom (void)
{
	if (qcvm->num_edicts + 8 < qcvm->max_edicts)
		return 1;

	int free_count = 0;
	for (int i = qcvm->reserved_edicts; i < qcvm->num_edicts; i++)
	{
		const edict_t *e = EDICT_NUM (i);
		if (e->free && (e->freetime < 2.0 || (qcvm->time - e->freetime) > 0.5))
		{
			if (++free_count >= 4)
				return 1;
		}
	}
	return 0;
}

static func_t SV_Gibs_FindSubRemove (void)
{
	const dfunction_t *sub_rem = ED_FindFunction ("SUB_Remove");
	if (sub_rem != NULL && sub_rem > qcvm->functions && sub_rem->first_statement > 0)
		return (func_t)(sub_rem - qcvm->functions);
	return 0;
}

static float SV_Gibs_RandRange (float lo, float hi)
{
	const float u = (float)(rand () & 0x7fff) / 32767.0f;
	return lo + (hi - lo) * u;
}

static void SV_Gibs_SetVec3 (vec3_t out, float x, float y, float z)
{
	out[0] = x;
	out[1] = y;
	out[2] = z;
}

static void SV_Gibs_SpawnMeatPiece (const char *mdl_name, const vec3_t origin, func_t think_fn)
{
	const char *cached = NULL;
	const int   midx = SV_Gibs_FindPrecachedModel (mdl_name, &cached);
	if (midx <= 0 || cached == NULL || think_fn == 0 || !SV_Gibs_HasEdictRoom ())
		return;

	edict_t *g = ED_Alloc ();
	if (g == NULL)
		return;

	g->v.classname = PR_SetEngineString ("gib");
	g->v.model = PR_SetEngineString (cached);
	g->v.modelindex = (float)midx;
	SV_Gibs_SetVec3 (g->v.origin,
	                 origin[0] + SV_Gibs_RandRange (-6.0f, 6.0f),
	                 origin[1] + SV_Gibs_RandRange (-6.0f, 6.0f),
	                 origin[2] + SV_Gibs_RandRange (0.0f, 8.0f));
	SV_Gibs_SetVec3 (g->v.mins, 0.0f, 0.0f, 0.0f);
	SV_Gibs_SetVec3 (g->v.maxs, 0.0f, 0.0f, 0.0f);
	SV_Gibs_SetVec3 (g->v.size, 0.0f, 0.0f, 0.0f);
	g->v.movetype = MOVETYPE_BOUNCE;
	g->v.solid = SOLID_NOT;
	SV_Gibs_SetVec3 (g->v.velocity,
	                 SV_Gibs_RandRange (-160.0f, 160.0f),
	                 SV_Gibs_RandRange (-160.0f, 160.0f),
	                 SV_Gibs_RandRange (140.0f, 300.0f));
	SV_Gibs_SetVec3 (g->v.avelocity,
	                 SV_Gibs_RandRange (0.0f, 600.0f),
	                 SV_Gibs_RandRange (0.0f, 600.0f),
	                 SV_Gibs_RandRange (0.0f, 600.0f));
	g->v.think = think_fn;
	g->v.nextthink = (float)(qcvm->time + 10.0 + SV_Gibs_RandRange (0.0f, 10.0f));
	SV_LinkEdict (g, false);
}

static void SV_Gibs_ConvertOrHideCorpse (edict_t *ed, const char *orig_mdl, const vec3_t org, int had_custom_chunks)
{
	const char *head_cached = NULL;
	const int   head_midx = SV_Gibs_FindMonsterHeadPrecache (orig_mdl, &head_cached);

	ed->v.think = 0;
	ed->v.nextthink = -1.0f;
	ed->v.takedamage = DAMAGE_NO;
	ed->v.solid = SOLID_NOT;
	ed->v.frame = 0.0f;
	ed->v.effects = 0.0f;
	ed->v.flags = (float)((int)ed->v.flags & ~FL_ONGROUND);
	VectorCopy (org, ed->v.origin);

	if (head_midx > 0 && head_cached != NULL && !had_custom_chunks)
	{
		ed->v.model = PR_SetEngineString (head_cached);
		ed->v.modelindex = (float)head_midx;
		ed->v.movetype = MOVETYPE_BOUNCE;
		SV_Gibs_SetVec3 (ed->v.mins, -16.0f, -16.0f, 0.0f);
		SV_Gibs_SetVec3 (ed->v.maxs, 16.0f, 16.0f, 56.0f);
		SV_Gibs_SetVec3 (ed->v.size, 32.0f, 32.0f, 56.0f);
		SV_Gibs_SetVec3 (ed->v.velocity,
		                 SV_Gibs_RandRange (-140.0f, 140.0f),
		                 SV_Gibs_RandRange (-140.0f, 140.0f),
		                 SV_Gibs_RandRange (180.0f, 320.0f));
		SV_Gibs_SetVec3 (ed->v.avelocity, 0.0f, SV_Gibs_RandRange (-360.0f, 360.0f), 0.0f);
	}
	else
	{
		ed->v.model = 0;
		ed->v.modelindex = 0.0f;
		ed->v.movetype = MOVETYPE_NONE;
		SV_Gibs_SetVec3 (ed->v.velocity, 0.0f, 0.0f, 0.0f);
		SV_Gibs_SetVec3 (ed->v.avelocity, 0.0f, 0.0f, 0.0f);
	}
	SV_LinkEdict (ed, false);
}

static int SV_Gibs_CanCrushEntity (const edict_t *ed, const char **out_mdl)
{
	if (ed == NULL || ed->free || ((int)ed->v.flags & FL_MONSTER) == 0 || ed->v.model == 0)
		return 0;

	const char *mdl = PR_GetString (ed->v.model);
	if (mdl == NULL || !mdl[0] || !strncmp (mdl, "progs/gib", 9) || !strncmp (mdl, "progs/h_", 8))
		return 0;

	*out_mdl = mdl;
	return 1;
}

static void SV_Gibs_PlayCrushAudio (edict_t *ed, int entnum, vec3_t org)
{
	if (SV_Gibs_FindPrecachedSound ("player/udeath.wav") > 0)
	{
		SV_StartSound (ed, org, 2, "player/udeath.wav", 255, 1.0f);
		return;
	}

	sfx_t *sfx = S_PrecacheSound ("player/udeath.wav");
	if (sfx != NULL)
		S_StartSound (entnum, 2, sfx, org, 1.0f, 1.0f);
}

int SV_Gibs_CrushCorpse (int entnum, const float pos_qu[3], int had_custom_chunks, int play_crush_audio)
{
	static const char *const kGibModels[] = {
		"progs/gib1.mdl",
		"progs/gib2.mdl",
		"progs/gib3.mdl",
		"progs/gib1.mdl",
	};

	if (!sv.active || sv.qcvm.edicts == NULL || entnum <= 0 || entnum >= sv.qcvm.num_edicts || pos_qu == NULL)
		return 0;

	qcvm_t     *prev_vm = QR_QCVM_PushTarget (qcvm, &sv.qcvm, PR_SwitchQCVM);
	edict_t    *ed = EDICT_NUM (entnum);
	const char *orig_mdl = "";
	if (!SV_Gibs_CanCrushEntity (ed, &orig_mdl))
	{
		QR_QCVM_PopTarget (prev_vm, &sv.qcvm, PR_SwitchQCVM);
		return 0;
	}

	vec3_t org = {pos_qu[0], pos_qu[1], pos_qu[2] + 8.0f};
	SV_Gibs_ConvertOrHideCorpse (ed, orig_mdl, org, had_custom_chunks);
	if (play_crush_audio != 0)
		SV_Gibs_PlayCrushAudio (ed, entnum, org);
	SV_StartParticle (org, vec3_origin, 73, 64);

	const func_t sub_rem_fn = SV_Gibs_FindSubRemove ();
	if (!had_custom_chunks)
	{
		for (size_t i = 0; i < countof (kGibModels); i++)
			SV_Gibs_SpawnMeatPiece (kGibModels[i], org, sub_rem_fn);
	}

	QR_QCVM_PopTarget (prev_vm, &sv.qcvm, PR_SwitchQCVM);
	return 1;
}

typedef enum
{
	SV_PROJ_NONE = 0,
	SV_PROJ_NAIL,
	SV_PROJ_SUPER_NAIL,
	SV_PROJ_ROCKET,
	SV_PROJ_GRENADE,
	SV_PROJ_OTHER
} sv_proj_kind_t;

static const dfunction_t *SV_Gibs_GetValidQcFunc (func_t fn)
{
	return (fn > 0u && fn < (func_t)qcvm->progs->numfunctions) ? &qcvm->functions[fn] : NULL;
}

static int SV_Gibs_IsGibModelOrEffect (const edict_t *ent, const char *mdl)
{
	if (((int)ent->v.effects & (EF_GIB | EF_ZOMGIB)) != 0)
		return 1;
	return !q_strncasecmp (mdl, "progs/gib", 9) || !q_strncasecmp (mdl, "progs/h_", 8) ||
	       !q_strncasecmp (mdl, "progs/zom_gib", 13);
}

static int SV_Gibs_IsGrenadeProjectile (const edict_t *ent, const char *classname, const char *mdl)
{
	const dfunction_t *touch_fn = SV_Gibs_GetValidQcFunc (ent->v.touch);
	const dfunction_t *think_fn = SV_Gibs_GetValidQcFunc (ent->v.think);

	if ((touch_fn != NULL && sv_gib_fn_grenade_touch != NULL && touch_fn == sv_gib_fn_grenade_touch) ||
	    (think_fn != NULL && sv_gib_fn_grenade_explode != NULL && think_fn == sv_gib_fn_grenade_explode))
		return 1;
	return SV_Ragdoll_StrContainsCI (classname, "grenade") || SV_Ragdoll_StrContainsCI (mdl, "grenade") ||
	       SV_Ragdoll_StrContainsCI (classname, "prox");
}

static int SV_Gibs_IsPlayerNailClass (const char *classname, const char *mdl)
{
	const int looks_nail = SV_Ragdoll_StrContainsCI (classname, "spike") ||
	                       SV_Ragdoll_StrContainsCI (classname, "nail") ||
	                       SV_Ragdoll_StrContainsCI (mdl, "spike");
	if (!looks_nail)
		return 0;
	if (SV_Ragdoll_StrContainsCI (classname, "wiz") || SV_Ragdoll_StrContainsCI (mdl, "w_spike"))
		return 0;
	if (SV_Ragdoll_StrContainsCI (classname, "knight") || SV_Ragdoll_StrContainsCI (mdl, "k_spike") ||
	    SV_Ragdoll_StrContainsCI (mdl, "v_spike"))
		return 0;
	return 1;
}

static int SV_Gibs_IsRocketClass (const char *classname, const char *mdl)
{
	if (SV_Ragdoll_StrContainsCI (classname, "rocket") || SV_Ragdoll_StrContainsCI (classname, "missile") ||
	    SV_Ragdoll_StrContainsCI (mdl, "missile") || SV_Ragdoll_StrContainsCI (mdl, "rocket"))
		return 1;
	return SV_Ragdoll_StrContainsCI (mdl, "lavaball") || SV_Ragdoll_StrContainsCI (mdl, "v_spike") ||
	       SV_Ragdoll_StrContainsCI (classname, "shaleb");
}

static sv_proj_kind_t SV_Gibs_ClassifyProjectile (const edict_t *ent)
{
	const int mt = (int)ent->v.movetype;
	if (mt != MOVETYPE_FLYMISSILE && mt != MOVETYPE_FLY && mt != MOVETYPE_BOUNCE && mt != MOVETYPE_TOSS)
		return SV_PROJ_NONE;

	const char *classname = SV_Ragdoll_PrString (ent->v.classname);
	const char *mdl = SV_Ragdoll_PrString (ent->v.model);
	if (SV_Gibs_IsGibModelOrEffect (ent, mdl))
		return SV_PROJ_NONE;

	if (SV_Gibs_IsGrenadeProjectile (ent, classname, mdl))
		return SV_PROJ_GRENADE;
	if (mt != MOVETYPE_FLYMISSILE && mt != MOVETYPE_FLY)
		return SV_PROJ_NONE;
	if (SV_Ragdoll_StrContainsCI (classname, "s_spike") || SV_Ragdoll_StrContainsCI (mdl, "s_spike"))
		return SV_PROJ_SUPER_NAIL;
	if (SV_Gibs_IsPlayerNailClass (classname, mdl))
		return SV_PROJ_NAIL;
	if (SV_Gibs_IsRocketClass (classname, mdl))
		return SV_PROJ_ROCKET;
	return SV_PROJ_OTHER;
}

static int SV_Gibs_TryDetonateGrenadeThink (edict_t *ent)
{
	if (ent->v.think == 0u || ent->v.think >= (func_t)qcvm->progs->numfunctions)
		return 0;

	dfunction_t *think_fn = &qcvm->functions[ent->v.think];
	const char  *fn_name = SV_Ragdoll_PrString (think_fn->s_name);
	if ((sv_gib_fn_grenade_explode == NULL || think_fn != sv_gib_fn_grenade_explode) &&
	    !SV_Ragdoll_StrContainsCI (fn_name, "explode"))
		return 0;

	const int old_self = pr_global_struct->self;
	const int old_other = pr_global_struct->other;
	pr_global_struct->time = qcvm->time;
	pr_global_struct->self = EDICT_TO_PROG (ent);
	pr_global_struct->other = EDICT_TO_PROG (EDICT_NUM (0));
	ent->v.nextthink = 0;
	PR_ExecuteProgram (ent->v.think);
	pr_global_struct->self = old_self;
	pr_global_struct->other = old_other;
	return 1;
}

typedef struct
{
	vec3_t hit_pos;
	vec3_t hit_normal;
	vec3_t flight_dir;
	float  hit_frac;
	float  radius;
	int    ignore_entnum;
} sv_proj_hit_ctx_t;

static int SV_Gibs_IsValidProjContext (const edict_t *ent, const trace_t *io_trace)
{
	if (qcvm != &sv.qcvm || !QR_PhysicsCore_HasActiveRagdolls ())
		return 0;
	if (ent == NULL || ent->free || ent == EDICT_NUM (0) || io_trace == NULL)
		return 0;
	return 1;
}

static int SV_Gibs_IsProjectileSweepEligible (const edict_t *ent)
{
	if (((int)ent->v.flags & (FL_CLIENT | FL_MONSTER | FL_ITEM)) != 0)
		return 0;
	if (ent->v.solid == SOLID_NOT || ent->v.solid == SOLID_TRIGGER || ent->v.solid == SOLID_BSP)
		return 0;
	return (ent->v.modelindex != 0.0f && ent->v.touch != 0) ? 1 : 0;
}

static void SV_Gibs_ResolveProjFlightDir (const edict_t *ent, const vec3_t start, const vec3_t end, vec3_t out_dir)
{
	VectorCopy (ent->v.velocity, out_dir);
	if (VectorNormalize (out_dir) > 0.1f)
		return;
	VectorSubtract (end, start, out_dir);
	if (VectorNormalize (out_dir) > 0.1f)
		return;
	out_dir[0] = 1.0f;
	out_dir[1] = 0.0f;
	out_dir[2] = 0.0f;
}

static void SV_Gibs_HandleGrenadeRagdollHit (edict_t *ent, edict_t *owner, const vec3_t start,
                                             const sv_proj_hit_ctx_t *hit, trace_t *io_trace)
{
	edict_t *world = EDICT_NUM (0);

	VectorCopy (hit->hit_pos, ent->v.origin);
	SV_LinkEdict (ent, true);
	if (SV_Gibs_TryDetonateGrenadeThink (ent))
	{
		VectorCopy (hit->hit_pos, io_trace->endpos);
		io_trace->fraction = 1.0f;
		io_trace->ent = NULL;
		return;
	}

	vec3_t ray_end = {
		hit->hit_pos[0] + 24.0f * hit->flight_dir[0],
		hit->hit_pos[1] + 24.0f * hit->flight_dir[1],
		hit->hit_pos[2] + 24.0f * hit->flight_dir[2],
	};
	const int has_quad = SV_Ragdoll_HasQuadDamage (owner);
	const qr_physics_direct_ray_desc_t rdesc = {
		.start_qu = {start[0], start[1], start[2]},
		.end_qu = {ray_end[0], ray_end[1], ray_end[2]},
		.radius_qu = hit->radius,
		.ignore_entnum = hit->ignore_entnum,
		.weapon_class = QR_WEAPON_GRENADE,
		.damage = 20.0f * (has_quad ? 4.0f : 1.0f),
		.has_quad = has_quad,
		.cut_seed = 1u,
		.suppress_auto_nail_pin = 0,
	};
	(void)QR_Physics_RecordDirectHitRayEx (&rdesc, NULL);
	SV_Impact (ent, world);
	VectorCopy (hit->hit_pos, io_trace->endpos);
	io_trace->fraction = hit->hit_frac;
	VectorCopy (hit->hit_normal, io_trace->plane.normal);
	io_trace->ent = world;
}

static void SV_Gibs_HandleNailOrOtherRagdollHit (edict_t *ent, sv_proj_kind_t kind, edict_t *owner, const vec3_t start,
                                                 const sv_proj_hit_ctx_t *hit, trace_t *io_trace)
{
	const int is_super_nail = (kind == SV_PROJ_SUPER_NAIL) ? 1 : 0;
	int       wpn = QR_WEAPON_MOD_NONEXPLOSIVE;
	float     base_dmg = 15.0f;
	int       is_nail = 0;

	if (is_super_nail)
	{
		wpn = QR_WEAPON_SUPER_NAILGUN;
		base_dmg = 18.0f;
		is_nail = 1;
	}
	else if (kind == SV_PROJ_NAIL)
	{
		wpn = QR_WEAPON_NAILGUN;
		base_dmg = 9.0f;
		is_nail = 1;
	}

	const int   has_quad = SV_Ragdoll_HasQuadDamage (owner);
	const float eff_dmg = base_dmg * (has_quad ? 4.0f : 1.0f);
	uint32_t    seed = (uint32_t)NUM_FOR_EDICT (ent) * 747796405u;
	seed ^= (uint32_t)(qcvm->time * 1000.0) * 2891336453u;
	seed ^= (uint32_t)(int)lrintf (hit->hit_pos[0] * 13.0f) * 277803737u;

	vec3_t ray_end = {
		hit->hit_pos[0] + 24.0f * hit->flight_dir[0],
		hit->hit_pos[1] + 24.0f * hit->flight_dir[1],
		hit->hit_pos[2] + 24.0f * hit->flight_dir[2],
	};

	const qr_physics_direct_ray_desc_t rdesc = {
		.start_qu = {start[0], start[1], start[2]},
		.end_qu = {ray_end[0], ray_end[1], ray_end[2]},
		.radius_qu = hit->radius,
		.ignore_entnum = hit->ignore_entnum,
		.weapon_class = wpn,
		.damage = eff_dmg,
		.has_quad = has_quad,
		.cut_seed = seed ? seed : 1u,
		.suppress_auto_nail_pin = is_nail,
	};
	qr_physics_direct_ray_out_t rout = {0};
	const int                   ray_hit = QR_Physics_RecordDirectHitRayEx (&rdesc, &rout);

	if (is_nail && ray_hit && rout.hit_entnum > 0 && !rout.severed && rout.retired_count == 0 &&
	    cls.state == ca_connected && cl.entities != NULL)
		R_PinnedNails_PinDirectRagdollImpact (rout.hit_entnum, rout.hit_pos_qu, hit->flight_dir, is_super_nail);

	ED_Free (ent);
	VectorCopy (hit->hit_pos, io_trace->endpos);
	io_trace->fraction = 1.0f;
	io_trace->ent = NULL;
}

int SV_Gibs_TryProjectileRagdollHit (edict_t *ent, const vec3_t start, trace_t *io_trace)
{
	if (!SV_Gibs_IsValidProjContext (ent, io_trace))
		return 0;

	if (sv_gib_vm != qcvm || sv_gib_progs != qcvm->progs)
		SV_Gibs_FindFunctions ();

	if (!SV_Gibs_IsProjectileSweepEligible (ent))
		return 0;

	const sv_proj_kind_t kind = SV_Gibs_ClassifyProjectile (ent);
	if (kind == SV_PROJ_NONE)
		return 0;

	edict_t          *world = EDICT_NUM (0);
	edict_t          *owner = (ent->v.owner != 0) ? PROG_TO_EDICT (ent->v.owner) : NULL;
	sv_proj_hit_ctx_t hit = {.hit_normal = {0.0f, 0.0f, 1.0f}, .ignore_entnum = -1};

	if (owner != NULL && owner != world && !owner->free)
		hit.ignore_entnum = NUM_FOR_EDICT (owner);
	hit.radius = (kind == SV_PROJ_ROCKET || kind == SV_PROJ_GRENADE) ? 4.5f : 2.0f;

	int rag_ent = 0;
	if (!QR_PhysicsCore_SweepRagdolls (start, io_trace->endpos, hit.radius, hit.ignore_entnum, &rag_ent,
	                                   hit.hit_pos, hit.hit_normal, &hit.hit_frac))
		return 0;

	SV_Gibs_ResolveProjFlightDir (ent, start, io_trace->endpos, hit.flight_dir);
	if (kind == SV_PROJ_ROCKET)
	{
		VectorCopy (hit.hit_pos, ent->v.origin);
		SV_LinkEdict (ent, true);
		SV_Impact (ent, world);
		VectorCopy (hit.hit_pos, io_trace->endpos);
		io_trace->fraction = 1.0f;
		io_trace->ent = NULL;
		return 1;
	}
	if (kind == SV_PROJ_GRENADE)
		SV_Gibs_HandleGrenadeRagdollHit (ent, owner, start, &hit, io_trace);
	else
		SV_Gibs_HandleNailOrOtherRagdollHit (ent, kind, owner, start, &hit, io_trace);
	return 1;
}

void SV_Gibs_Init (void)
{
	Cvar_RegisterVariable (&gibs_damage_vector);
}
