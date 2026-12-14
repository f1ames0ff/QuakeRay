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

#ifndef QR_MONSTER_RULES_H
#define QR_MONSTER_RULES_H

#include <qray/physics.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum qr_monster_tier_e
{
	QR_MONSTER_TIER_SMALL = 0,
	QR_MONSTER_TIER_MEDIUM = 1,
	QR_MONSTER_TIER_LARGE = 2
} qr_monster_tier_t;

typedef enum qr_weapon_class_e
{
	QR_WEAPON_UNKNOWN = 0,
	QR_WEAPON_AXE = 1,
	QR_WEAPON_SHOTGUN = 2,
	QR_WEAPON_SUPER_SHOTGUN = 3,
	QR_WEAPON_NAILGUN = 4,
	QR_WEAPON_SUPER_NAILGUN = 5,
	QR_WEAPON_GRENADE = 6,
	QR_WEAPON_ROCKET = 7,
	QR_WEAPON_LIGHTNING = 8,
	QR_WEAPON_MOD_EXPLOSIVE = 9,
	QR_WEAPON_MOD_NONEXPLOSIVE = 10
} qr_weapon_class_t;

typedef enum qr_kill_dismember_mode_e
{
	QR_KILL_DISMEMBER_NONE = 0,
	QR_KILL_DISMEMBER_PARTIAL_RAGDOLL = 1,
	QR_KILL_DISMEMBER_FULL_CHUNKS = 2
} qr_kill_dismember_mode_t;

typedef struct qr_kill_dismember_plan_s
{
	int allow_gib;
	int mode;
	int sever_count;
	int clamp_overkill;
} qr_kill_dismember_plan_t;

typedef enum qr_gore_sound_kind_e
{
	QR_GORE_SOUND_NONE = 0,
	QR_GORE_SOUND_ORIGINAL_GIB = 1,
	QR_GORE_SOUND_LIMB_SEVER = 2
} qr_gore_sound_kind_t;

void QR_MonsterRules_InitDefaults (void);
int  QR_MonsterRules_LoadYamlBuffer (const char *yaml_text, size_t len);
void QR_MonsterRules_Shutdown (void);

int QR_MonsterRules_MatchPattern (const char *pattern, const char *text);
int QR_Monster_IsExcludedBoss (const char *model_name, const char *classname, int has_bossflag);
int QR_Model_CanUseRagdoll (const char *model_name, int model_flags);
qr_monster_tier_t QR_Monster_GetTier (const char *model_name, const char *classname, float *out_total_mass_kg);
int               QR_Monster_CanWallPin (const char *model_name, const char *classname, qr_monster_tier_t tier);
int QR_Monster_ClassifyDismemberZone (float z_min, float z_max, float hit_z, int has_impulse);
int QR_Monster_ShouldClampOverkillOnKilled (int dismember_enabled, int ragdoll_enabled, int nogib,
                                           int single_limb_only, int has_dismember_cuts, int hit_zone);
int QR_Monster_EvalGibThreshold (float health, int has_gibondeath, float gibondeath, int has_gibhealth,
                                 float gibhealth, const char *model_name, const char *classname);
int QR_Monster_IsNoGib (const char *model_name, const char *classname);
typedef struct qr_kill_dismember_query_s
{
	int      allow_gib;
	int      nogib;
	int      dismember_enabled;
	int      ragdoll_enabled;
	int      has_rig;
	int      is_large;
	int      weapon_class;
	float    damage;
	uint32_t cut_seed;
	int      has_quad;
	int      total_non_torso_parts;
} qr_kill_dismember_query_t;

int QR_Monster_ComputeSeverCount (int weapon_class, float damage, uint32_t cut_seed, int is_large, int has_quad,
                                  int total_non_torso_parts);
qr_kill_dismember_plan_t QR_Monster_ResolveKillDismember (const qr_kill_dismember_query_t *q);
qr_gore_sound_kind_t     QR_Monster_ResolveInitialKillSound (int allow_gib, int sever_count, int limb_severed);
qr_gore_sound_kind_t     QR_Monster_ResolvePostDeathSound (int is_crush_gib, int severed_or_retired);
int                      QR_Monster_ShouldSuppressDeathGroan (int kill_mode, int sever_count);
void                     QR_PhysicsHost_FillCoreConfig (qr_physics_config_t *out_cfg);
void                     QR_Rig_ApplyQuakeRules (qr_rig_t *rig, const char *model_name);

#ifdef __cplusplus
}
#endif

#endif // QR_MONSTER_RULES_H
