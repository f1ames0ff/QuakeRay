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

cvar_t gibs_damage_vector = { "gibs_damage_vector", "1", CVAR_ARCHIVE };

#define SV_GIB_MARKS      64
#define SV_RAGDOLL_DMGS   32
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
static dfunction_t *sv_gib_fn_throwhead;
static dfunction_t *sv_gib_fn_beam;
static dfunction_t *sv_gib_fn_beamd;
static int          sv_gib_bossflag_ofs = -1;

static sv_ragdoll_dmg_t sv_ragdoll_dmgs[SV_RAGDOLL_DMGS];
static uint32_t         sv_ragdoll_dmg_cursor;

static qboolean sv_gib_spawn_pending;
static qboolean sv_gib_suppress_pending;
static edict_t *sv_suppress_gibs_owner;
static double   sv_suppress_gibs_time = -1.0;
static qboolean sv_gib_damage_valid;
static vec3_t   sv_gib_damage_dir;
static float    sv_gib_damage_amount;
static float    sv_gib_damage_time;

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
	sv_gib_fn_throwhead = ED_FindFunction ("ThrowHead");
	sv_gib_fn_beam = ED_FindFunction ("LightningDamage");
	sv_gib_fn_beamd = ED_FindFunction ("T_BeamDamage");
	sv_gib_bossflag_ofs = ED_FindFieldOffset ("bossflag");

	sv_gib_spawn_pending = false;
	sv_gib_suppress_pending = false;
	sv_suppress_gibs_owner = NULL;
	sv_suppress_gibs_time = -1.0;
	sv_gib_damage_valid = false;
	for (i = 0; i < SV_RAGDOLL_DMGS; i++)
		sv_ragdoll_dmgs[i] = (sv_ragdoll_dmg_t){0};
	sv_ragdoll_dmg_cursor = 0u;

	for (i = 0; i < SV_GIB_MARKS; i++)
		sv_gib_marks[i].ed = NULL;

	sv_gib_mark_count = 0;
}

static void SV_Ragdoll_ResolveHitPos (edict_t *targ, edict_t *inflictor, edict_t *attacker,
                                      const vec3_t targ_center, int is_explosion, vec3_t out_pos)
{
	edict_t *world = EDICT_NUM (0);

	if (!is_explosion && pr_global_struct != NULL && PROG_TO_EDICT (pr_global_struct->trace_ent) == targ)
		VectorCopy (pr_global_struct->trace_endpos, out_pos);
	else if (inflictor != NULL && inflictor != world && inflictor != attacker)
		VectorCopy (inflictor->v.origin, out_pos);
	else
		VectorCopy (targ_center, out_pos);
}

static void SV_Ragdoll_ResolveHitDir (edict_t *inflictor, edict_t *attacker, const vec3_t targ_center,
                                      const vec3_t src_pos, vec3_t out_dir)
{
	edict_t *world = EDICT_NUM (0);
	vec3_t   delta;

	if (inflictor != NULL && inflictor != world && inflictor != attacker &&
	    VectorLength (inflictor->v.velocity) > 10.0f)
		VectorCopy (inflictor->v.velocity, delta);
	else
		VectorSubtract (targ_center, src_pos, delta);

	if (VectorLength (delta) > 0.1f)
	{
		VectorNormalize (delta);
		VectorCopy (delta, out_dir);
		return;
	}
	out_dir[0] = 1.0f;
	out_dir[1] = 0.0f;
	out_dir[2] = 0.0f;
}

static void SV_Ragdoll_RecordTargetDamage (edict_t *targ, edict_t *inflictor, edict_t *attacker,
                                           dfunction_t *caller, float damage)
{
	edict_t          *world = EDICT_NUM (0);
	vec3_t            targ_center, src_pos;
	const char       *inf_cls = "";
	sv_ragdoll_dmg_t *slot;

	for (int a = 0; a < 3; a++)
		targ_center[a] = targ->v.origin[a] + 0.5f * (targ->v.mins[a] + targ->v.maxs[a]);

	if (inflictor != NULL && inflictor != world)
		VectorCopy (inflictor->v.origin, src_pos);
	else if (attacker != NULL && attacker != world)
		VectorCopy (attacker->v.origin, src_pos);
	else
		VectorCopy (targ_center, src_pos);

	slot = &sv_ragdoll_dmgs[sv_ragdoll_dmg_cursor % SV_RAGDOLL_DMGS];
	sv_ragdoll_dmg_cursor++;
	slot->targ = targ;
	slot->time = qcvm->time;
	slot->impulse.has_impulse = 1;
	slot->impulse.damage = damage;

	if (inflictor != NULL && inflictor != world && inflictor->v.classname)
		inf_cls = PR_GetString (inflictor->v.classname);
	slot->impulse.is_explosion = (caller == sv_gib_fn_radius || strstr (inf_cls, "missile") ||
	                              strstr (inf_cls, "grenade") || strstr (inf_cls, "rocket"))
	                                 ? 1
	                                 : 0;

	SV_Ragdoll_ResolveHitPos (targ, inflictor, attacker, targ_center, slot->impulse.is_explosion,
	                          slot->impulse.hit_pos_qu);
	SV_Ragdoll_ResolveHitDir (inflictor, attacker, targ_center, src_pos, slot->impulse.hit_dir);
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

static int SV_Ragdoll_TryHandleDismember (edict_t *targ, const char *mdl, const char *cls, qr_ragdoll_impulse_t *imp)
{
	qmodel_t *mod = SV_ModelForIndex ((int)targ->v.modelindex);
	if (mod == NULL || mod->qr_rig == NULL || !QR_Physics_IsDismemberEnabled ())
		return 0;
	if (!imp->is_explosion && targ->v.health >= -35.0f)
		return 0;

	if (QR_Monster_GetTier (mdl, cls, NULL) == QR_MONSTER_TIER_LARGE)
	{
		if (targ->v.health < -1.0f)
			targ->v.health = -1.0f;
		imp->is_explosion = 1;
		return 0;
	}

	QR_Physics_RecordServerDismember (NUM_FOR_EDICT (targ), mod, (int)targ->v.frame, (int)targ->v.skin,
	                                  targ->v.origin, targ->v.angles, imp);
	sv_suppress_gibs_owner = targ;
	sv_suppress_gibs_time = qcvm->time;
	return 1;
}

static int SV_Ragdoll_ShouldPreserveKnockdown (const char *mdl, const char *cls, float health)
{
	if (health < -35.0f)
		return 0;
	return SV_Ragdoll_StrContainsCI (cls, "zombie") || SV_Ragdoll_StrContainsCI (mdl, "zombie") ||
	       SV_Ragdoll_StrContainsCI (cls, "mummy") || SV_Ragdoll_StrContainsCI (mdl, "mummy");
}

static void SV_Ragdoll_OnKilled (void)
{
	edict_t *world = EDICT_NUM (0);
	edict_t *targ = PROG_TO_EDICT (SV_Ragdoll_ReadGlobalInt (OFS_PARM0));

	if (targ == NULL || targ == world || targ->free || ((int)targ->v.flags & FL_MONSTER) == 0)
		return;

	const char *mdl = targ->v.model ? PR_GetString (targ->v.model) : "";
	const char *cls = targ->v.classname ? PR_GetString (targ->v.classname) : "";
	if (SV_Ragdoll_ShouldPreserveKnockdown (mdl, cls, targ->v.health))
		return;

	int has_boss = 0;
	if (sv_gib_bossflag_ofs >= 0)
	{
		const eval_t *val = GetEdictFieldValue (targ, sv_gib_bossflag_ofs);
		has_boss = (val != NULL && val->_float != 0.0f) ? 1 : 0;
	}
	if (QR_Monster_IsExcludedBoss (mdl, cls, has_boss))
		return;

	qr_ragdoll_impulse_t imp = SV_Ragdoll_CollectRecentImpulse (targ);
	if (SV_Ragdoll_TryHandleDismember (targ, mdl, cls, &imp))
		return;

	QR_Physics_RecordServerKill (NUM_FOR_EDICT (targ), &imp);
}

static void SV_Gibs_CaptureDamage (dfunction_t *caller)
{
	edict_t *world = EDICT_NUM (0);
	edict_t *targ = PROG_TO_EDICT (((int *)qcvm->globals)[OFS_PARM0]);
	edict_t *inflictor = PROG_TO_EDICT (((int *)qcvm->globals)[OFS_PARM0 + 3]);
	edict_t *attacker = PROG_TO_EDICT (((int *)qcvm->globals)[OFS_PARM0 + 6]);
	float    damage = ((float *)qcvm->globals)[OFS_PARM0 + 9];
	vec3_t   from, dir;

	if (targ == NULL || targ == world)
		return;

	SV_Ragdoll_RecordTargetDamage (targ, inflictor, attacker, caller, damage);

	if (caller == sv_gib_fn_beam || caller == sv_gib_fn_beamd || !CVAR_TO_BOOL (gibs_damage_vector))
		return;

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

static void SV_Gibs_HandleThrowCall (dfunction_t *callee)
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
	if (self_ed != NULL && self_ed != EDICT_NUM (0))
		QR_Physics_CancelServerKill (NUM_FOR_EDICT (self_ed));
	if (callee == sv_gib_fn_throwhead)
	{
		if (suppress)
		{
			self_ed->alpha = ENTALPHA_ZERO;
			self_ed->v.effects = (float)((int)self_ed->v.effects & ~(EF_GIB | EF_ZOMGIB));
			SV_Gibs_MarkHidden (self_ed);
		}
		else
			SV_Gibs_Mark (self_ed);
	}
	else if (suppress)
		sv_gib_suppress_pending = true;
}

void SV_Gibs_OnCall (dfunction_t *callee, dfunction_t *caller)
{
	if (qcvm != &sv.qcvm)
		return;

	if (sv_gib_vm != qcvm || sv_gib_progs != qcvm->progs)
		SV_Gibs_FindFunctions ();

	if (callee == sv_gib_fn_throwgib || callee == sv_gib_fn_throwhead)
	{
		SV_Gibs_HandleThrowCall (callee);
		return;
	}

	if (callee == sv_gib_fn_killed)
	{
		SV_Ragdoll_OnKilled ();
		return;
	}

	if (callee == sv_gib_fn_damage)
		SV_Gibs_CaptureDamage (caller);
}

void SV_Gibs_OnSpawn (edict_t *ed)
{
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
	sv_gib_damage_valid = false;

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

static void SV_Gibs_ConvertOrHideCorpse (edict_t *ed, const char *orig_mdl, const vec3_t org)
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

	if (head_midx > 0 && head_cached != NULL && !QR_Physics_IsDismemberEnabled ())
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

int SV_Gibs_CrushCorpse (int entnum, const float pos_qu[3])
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
	SV_Gibs_ConvertOrHideCorpse (ed, orig_mdl, org);
	SV_Gibs_PlayCrushAudio (ed, entnum, org);
	SV_StartParticle (org, vec3_origin, 73, 64);

	const func_t sub_rem_fn = SV_Gibs_FindSubRemove ();
	if (!QR_Physics_IsDismemberEnabled ())
	{
		for (size_t i = 0; i < countof (kGibModels); i++)
			SV_Gibs_SpawnMeatPiece (kGibModels[i], org, sub_rem_fn);
	}

	QR_QCVM_PopTarget (prev_vm, &sv.qcvm, PR_SwitchQCVM);
	return 1;
}

void SV_Gibs_Init (void)
{
	Cvar_RegisterVariable (&gibs_damage_vector);
}
