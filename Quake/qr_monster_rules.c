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

#include "qr_monster_rules.h"
#include "qr_spatial_adapter.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <yaml.h>

#define QR_RULE_MAX_ENTRIES 128
#define QR_RULE_MAX_PATTERN 96

#define QR_EF_GIB    4
#define QR_EF_ROTATE 8
#define QR_EF_ZOMGIB 32

typedef struct
{
	char   items[QR_RULE_MAX_ENTRIES][QR_RULE_MAX_PATTERN];
	size_t count;
} qr_pattern_list_t;

typedef struct
{
	int               initialized;
	qr_pattern_list_t excluded_models;
	qr_pattern_list_t excluded_classnames;
	qr_pattern_list_t large_monsters;
} qr_monster_rules_state_t;

static qr_monster_rules_state_t g_rules;

static int ToLowerAscii (unsigned char c)
{
	if (c >= 'A' && c <= 'Z')
		return c + ('a' - 'A');
	return c;
}

static char NormalizePathChar (char c)
{
	if (c == '\\')
		return '/';
	return (char)ToLowerAscii ((unsigned char)c);
}

int QR_MonsterRules_MatchPattern (const char *pattern, const char *text)
{
	const char *p = pattern;
	const char *s = text;
	const char *star_p = NULL;
	const char *star_s = NULL;

	if (!pattern || !text)
		return 0;

	while (*s != '\0')
	{
		if (*p == '*')
		{
			star_p = p++;
			star_s = s;
		}
		else if (*p == '?' || NormalizePathChar (*p) == NormalizePathChar (*s))
		{
			p++;
			s++;
		}
		else if (star_p != NULL)
		{
			p = star_p + 1;
			s = ++star_s;
		}
		else
		{
			return 0;
		}
	}

	while (*p == '*')
		p++;
	return (*p == '\0') ? 1 : 0;
}

static void CopyStrSafe (char *dst, size_t dst_size, const char *src)
{
	size_t len;

	if (!dst || dst_size == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	len = strlen (src);
	if (len >= dst_size)
		len = dst_size - 1;
	for (size_t i = 0; i < len; i++)
		dst[i] = src[i];
	dst[len] = '\0';
}

static void PatternList_Clear (qr_pattern_list_t *list)
{
	list->count = 0;
}

static void PatternList_Add (qr_pattern_list_t *list, const char *pat)
{
	size_t i;

	if (!pat || !pat[0] || list->count >= QR_RULE_MAX_ENTRIES)
		return;
	for (i = 0; i < list->count; i++)
	{
		if (strcmp (list->items[i], pat) == 0)
			return;
	}
	CopyStrSafe (list->items[list->count], QR_RULE_MAX_PATTERN, pat);
	list->count++;
}

static void PatternList_AddArray (qr_pattern_list_t *list, const char *const *pats, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
		PatternList_Add (list, pats[i]);
}

static int PatternList_Matches (const qr_pattern_list_t *list, const char *text)
{
	size_t i;

	if (!text || !text[0])
		return 0;
	for (i = 0; i < list->count; i++)
	{
		if (QR_MonsterRules_MatchPattern (list->items[i], text))
			return 1;
	}
	return 0;
}

void QR_MonsterRules_InitDefaults (void)
{
	static const char *const kDefaultExcludedModels[] = {
		"progs/boss.mdl", "progs/boss.*", "progs/oldone.mdl", "progs/oldone.*",
		"progs/armabody.mdl", "progs/armalegs.mdl", "progs/dragon.mdl", "progs/overlord.mdl",
		"progs/lavaman.mdl", "progs/lavaman.*", "progs/s_wrath.mdl", "progs/s_wrath.*",
		"*armabody*", "*armalegs*", "*mon_boss*", "*youngone*",
	};
	static const char *const kDefaultExcludedClasses[] = {
		"monster_boss", "monster_oldone", "monster_armagon", "monster_dragon",
		"monster_overlord", "monster_wrath_overlord", "monster_lava_man", "monster_super_wrath",
		"monster_chthon*", "monster_shub*", "monster_eidolon*", "monster_icegolem*", "monster_nour*",
	};
	static const char *const kDefaultLargeMonsters[] = {
		"monster_shambler", "monster_shalrath", "monster_ogre*", "monster_hell_knight", "monster_demon*", "monster_morph",
		"*shambler.*", "*shalrath.*", "*ogre.*", "*hknight.*", "*demon.*", "*morph_*", "*minotaur*", "*golem*",
	};

	PatternList_Clear (&g_rules.excluded_models);
	PatternList_Clear (&g_rules.excluded_classnames);
	PatternList_Clear (&g_rules.large_monsters);

	PatternList_AddArray (&g_rules.excluded_models, kDefaultExcludedModels,
	                      sizeof (kDefaultExcludedModels) / sizeof (kDefaultExcludedModels[0]));
	PatternList_AddArray (&g_rules.excluded_classnames, kDefaultExcludedClasses,
	                      sizeof (kDefaultExcludedClasses) / sizeof (kDefaultExcludedClasses[0]));
	PatternList_AddArray (&g_rules.large_monsters, kDefaultLargeMonsters,
	                      sizeof (kDefaultLargeMonsters) / sizeof (kDefaultLargeMonsters[0]));

	g_rules.initialized = 1;
}

static void EnsureInitialized (void)
{
	if (!g_rules.initialized)
		QR_MonsterRules_InitDefaults ();
}

static void LoadYamlSequence (yaml_document_t *doc, int node_id, qr_pattern_list_t *list)
{
	yaml_node_t      *seq = yaml_document_get_node (doc, node_id);
	yaml_node_item_t *it;

	if (!seq || seq->type != YAML_SEQUENCE_NODE)
		return;

	for (it = seq->data.sequence.items.start; it < seq->data.sequence.items.top; it++)
	{
		yaml_node_t *item = yaml_document_get_node (doc, *it);
		if (item && item->type == YAML_SCALAR_NODE && item->data.scalar.value)
			PatternList_Add (list, (const char *)item->data.scalar.value);
	}
}

static void ApplyYamlMapping (yaml_document_t *doc, yaml_node_t *root)
{
	yaml_node_pair_t *pair;

	if (!root || root->type != YAML_MAPPING_NODE)
		return;

	for (pair = root->data.mapping.pairs.start; pair < root->data.mapping.pairs.top; pair++)
	{
		yaml_node_t *key = yaml_document_get_node (doc, pair->key);
		const char  *kstr;

		if (!key || key->type != YAML_SCALAR_NODE || !key->data.scalar.value)
			continue;

		kstr = (const char *)key->data.scalar.value;
		if (strcmp (kstr, "excluded_models") == 0)
			LoadYamlSequence (doc, pair->value, &g_rules.excluded_models);
		else if (strcmp (kstr, "excluded_classnames") == 0)
			LoadYamlSequence (doc, pair->value, &g_rules.excluded_classnames);
		else if (strcmp (kstr, "large_monsters") == 0)
			LoadYamlSequence (doc, pair->value, &g_rules.large_monsters);
	}
}

int QR_MonsterRules_LoadYamlBuffer (const char *yaml_text, size_t len)
{
	yaml_parser_t   parser;
	yaml_document_t doc;
	yaml_node_t    *root;

	EnsureInitialized ();

	if (!yaml_text || len == 0)
		return 0;

	if (!yaml_parser_initialize (&parser))
		return 0;

	yaml_parser_set_input_string (&parser, (const unsigned char *)yaml_text, len);
	if (!yaml_parser_load (&parser, &doc))
	{
		yaml_parser_delete (&parser);
		return 0;
	}

	root = yaml_document_get_root_node (&doc);
	ApplyYamlMapping (&doc, root);

	yaml_document_delete (&doc);
	yaml_parser_delete (&parser);
	return 1;
}

void QR_MonsterRules_Shutdown (void)
{
	static const qr_monster_rules_state_t kEmptyRules = {0};
	g_rules = kEmptyRules;
}

int QR_Monster_IsExcludedBoss (const char *model_name, const char *classname, int has_bossflag)
{
	EnsureInitialized ();

	if (has_bossflag)
		return 1;
	if (PatternList_Matches (&g_rules.excluded_models, model_name))
		return 1;
	if (PatternList_Matches (&g_rules.excluded_classnames, classname))
		return 1;
	return 0;
}

int QR_Model_CanUseRagdoll (const char *model_name, int model_flags)
{
	static const char *const kNonMonsterPatterns[] = {
		"progs/v_*",       "progs/w_*",        "progs/h_*",       "progs/gib*",
		"progs/zom_gib*",  "progs/player.*",   "progs/eyes.*",    "*spike*",
		"*missile*",       "*grenade*",        "*laser*",         "*bolt*",
		"*flame*",         "*lavaball*",       "*teleport*",      "*s_explod*",
		"*brk_*",          "*misc_*",          "*proj_*",         "*_glow.*",
		"*_elec.*",        "*corpse_*",        "*dance_player*",  "*timemach*",
		"*timecore*",      "*pendulum*",       "*sphere*",        "*shield*",
		"*sword.*",        "*playham*",        "*spikmine*",      "*proxbomb*",
		"*rubble*",        "*wrtgb*",          "*wrthgib*",       "*drggib*",
		"*statgib*",       "*eelgib*",         "*eelhead*",       "*timegib*",
		"*k_spike*",       "*v_spike*",        "*w_spike*",       "*s_light*",
		"*ammo_*",         "*trap_*",          "*buzzsaw*",       "*rockup*",
		"*tarbaby*",       "*mon_boil*",
		"maps/*",
	};
	size_t i;

	if (!model_name || !model_name[0] || model_name[0] == '*')
		return 0;
	if ((model_flags & (QR_EF_GIB | QR_EF_ZOMGIB | QR_EF_ROTATE)) != 0)
		return 0;

	for (i = 0; i < sizeof (kNonMonsterPatterns) / sizeof (kNonMonsterPatterns[0]); i++)
	{
		if (QR_MonsterRules_MatchPattern (kNonMonsterPatterns[i], model_name))
			return 0;
	}

	return 1;
}

qr_monster_tier_t QR_Monster_GetTier (const char *model_name, const char *classname, float *out_total_mass_kg)
{
	static const char *const kSmallPatterns[] = {
		"*dog*", "*fish*", "*rotfish*", "monster_army", "*soldier*", "*grunt*",
		"*spawn*", "*tarbaby*", "*spider*", "*vorling*",
	};
	size_t i;

	EnsureInitialized ();

	if (PatternList_Matches (&g_rules.large_monsters, model_name) ||
	    PatternList_Matches (&g_rules.large_monsters, classname))
	{
		if (out_total_mass_kg)
			*out_total_mass_kg = 150.0f;
		return QR_MONSTER_TIER_LARGE;
	}

	for (i = 0; i < sizeof (kSmallPatterns) / sizeof (kSmallPatterns[0]); i++)
	{
		if ((model_name && QR_MonsterRules_MatchPattern (kSmallPatterns[i], model_name)) ||
		    (classname && QR_MonsterRules_MatchPattern (kSmallPatterns[i], classname)))
		{
			if (out_total_mass_kg)
				*out_total_mass_kg = 35.0f;
			return QR_MONSTER_TIER_SMALL;
		}
	}

	if (out_total_mass_kg)
		*out_total_mass_kg = 75.0f;
	return QR_MONSTER_TIER_MEDIUM;
}

int QR_Monster_CanWallPin (const char *model_name, const char *classname, qr_monster_tier_t tier)
{
	if (tier == QR_MONSTER_TIER_LARGE)
		return 0;
	if (QR_Monster_IsExcludedBoss (model_name, classname, 0) != 0)
		return 0;
	return 1;
}

int QR_Monster_ClassifyDismemberZone (float z_min, float z_max, float hit_z, int has_impulse)
{
	float span;
	float height;
	float z_frac;

	if (!has_impulse)
		return 0;

	span = z_max - z_min;
	height = (span > 16.0f) ? span : 16.0f;
	z_frac = (hit_z - z_min) / height;
	if (z_frac >= 0.25f && z_frac <= 0.80f)
		return 0;
	if (z_frac > 0.80f)
		return 1;
	return 2;
}

int QR_Monster_ShouldClampOverkillOnKilled (int dismember_enabled, int ragdoll_enabled, int nogib,
                                           int single_limb_only, int has_dismember_cuts, int hit_zone)
{
	(void)hit_zone;
	if (nogib != 0)
		return ragdoll_enabled ? 1 : 0;
	if (single_limb_only != 0)
		return (dismember_enabled && ragdoll_enabled && has_dismember_cuts) ? 1 : 0;
	return 0;
}

static int StrContainsCI (const char *hay, const char *needle)
{
	size_t nlen;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (const char *p = hay; *p != '\0'; p++)
	{
		size_t k = 0;
		while (k < nlen && ToLowerAscii ((unsigned char)p[k]) == ToLowerAscii ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

static int MatchEitherCI (const char *cls, const char *mdl, const char *cls_pat, const char *mdl_pat)
{
	return (cls_pat && StrContainsCI (cls, cls_pat)) || (mdl_pat && StrContainsCI (mdl, mdl_pat));
}

int QR_Monster_EvalGibThreshold (float health, int has_gibondeath, float gibondeath, int has_gibhealth,
                                 float gibhealth, const char *model_name, const char *classname)
{
	static const struct
	{
		const char *cls_pat;
		const char *mdl_pat;
		float       threshold;
	} kThresholds[] = {
		{"shalrath", "shalrath", -90.0f},
		{"ogre", "ogre", -80.0f},
		{"demon", "demon", -80.0f},
		{"shambler", "shambler", -60.0f},
		{"morph", "morph_", -60.0f},
		{"eel", "eel", -12.0f},
		{"knight", "knight", -40.0f},
		{"wizard", "wizard", -40.0f},
		{"soldier", "soldier", -35.0f},
		{"army", NULL, -35.0f},
		{"dog", "dog", -35.0f},
		{"enforcer", "enforcer", -35.0f},
		{"gremlin", "grem", -35.0f},
		{"scourge", "scor", -35.0f},
	};
	size_t i;

	if (has_gibondeath && gibondeath != 0.0f)
		return 1;
	if (has_gibhealth)
	{
		if (gibhealth <= -299.0f)
			return 0;
		if (gibhealth < 0.0f)
			return (health < (gibhealth + 1.0f)) ? 1 : 0;
	}

	if (MatchEitherCI (classname, model_name, "fish", "fish"))
		return 0;
	if (MatchEitherCI (classname, model_name, "zombie", "zombie") ||
	    MatchEitherCI (classname, model_name, "mummy", "mummy"))
		return 1;

	for (i = 0; i < sizeof (kThresholds) / sizeof (kThresholds[0]); i++)
	{
		if (MatchEitherCI (classname, model_name, kThresholds[i].cls_pat, kThresholds[i].mdl_pat))
			return (health < kThresholds[i].threshold) ? 1 : 0;
	}
	return (health < -40.0f) ? 1 : 0;
}

int QR_Monster_IsNoGib (const char *model_name, const char *classname)
{
	return MatchEitherCI (classname, model_name, "fish", "fish") ? 1 : 0;
}

static void ResolveWeaponSeverRange (int weapon_class, int *out_lo, int *out_hi,
                                     float *out_dmg_lo, float *out_dmg_hi)
{
	*out_lo = 1;
	*out_hi = 2;
	*out_dmg_lo = 15.0f;
	*out_dmg_hi = 50.0f;

	switch (weapon_class)
	{
	case QR_WEAPON_SUPER_SHOTGUN:
		*out_lo = 2;
		*out_hi = 3;
		*out_dmg_lo = 20.0f;
		*out_dmg_hi = 60.0f;
		break;
	case QR_WEAPON_ROCKET:
	case QR_WEAPON_GRENADE:
	case QR_WEAPON_MOD_EXPLOSIVE:
		*out_lo = 3;
		*out_hi = 5;
		*out_dmg_lo = 40.0f;
		*out_dmg_hi = 140.0f;
		break;
	case QR_WEAPON_SHOTGUN:
	case QR_WEAPON_NAILGUN:
	case QR_WEAPON_SUPER_NAILGUN:
	case QR_WEAPON_AXE:
		*out_lo = 1;
		*out_hi = 1;
		break;
	case QR_WEAPON_MOD_NONEXPLOSIVE:
	case QR_WEAPON_UNKNOWN:
	default:
		break;
	}
}

int QR_Monster_ComputeSeverCount (int weapon_class, float damage, uint32_t cut_seed, int is_large, int has_quad,
                                  int total_non_torso_parts)
{
	int    lo, hi, n;
	float  dmg_lo, dmg_hi;
	double t, seed_frac;

	if (total_non_torso_parts <= 0)
		return 0;

	if (is_large != 0)
	{
		n = (has_quad != 0) ? 2 : 1;
		return (n > total_non_torso_parts) ? total_non_torso_parts : n;
	}

	if (weapon_class == QR_WEAPON_LIGHTNING)
		return total_non_torso_parts;

	ResolveWeaponSeverRange (weapon_class, &lo, &hi, &dmg_lo, &dmg_hi);

	if (lo >= hi)
	{
		n = lo;
	}
	else
	{
		t = ((double)damage - (double)dmg_lo) / ((double)dmg_hi - (double)dmg_lo);
		if (!(t > 0.0))
			t = 0.0;
		if (t > 1.0)
			t = 1.0;
		seed_frac = (double)(cut_seed & 0xFFFFu) / 65536.0;
		n = lo + (int)floor (t * (double)(hi - lo) + seed_frac);
		n = (n < lo) ? lo : ((n > hi) ? hi : n);
	}

	return (n > total_non_torso_parts) ? total_non_torso_parts : n;
}

qr_kill_dismember_plan_t QR_Monster_ResolveKillDismember (const qr_kill_dismember_query_t *q)
{
	qr_kill_dismember_plan_t plan = {0};

	if (q == NULL)
		return plan;

	if (q->nogib != 0)
	{
		plan.clamp_overkill = (q->ragdoll_enabled && q->has_rig) ? 1 : 0;
		return plan;
	}
	if (q->allow_gib == 0)
		return plan;

	plan.allow_gib = 1;
	if (!q->dismember_enabled || q->total_non_torso_parts <= 0)
		return plan;

	const int n = QR_Monster_ComputeSeverCount (q->weapon_class, q->damage, q->cut_seed, q->is_large,
	                                            q->has_quad, q->total_non_torso_parts);
	if (n <= 0)
		return plan;

	if (n < q->total_non_torso_parts && q->ragdoll_enabled && q->has_rig)
	{
		plan.mode = QR_KILL_DISMEMBER_PARTIAL_RAGDOLL;
		plan.sever_count = n;
		plan.clamp_overkill = 1;
	}
	else
	{
		plan.mode = QR_KILL_DISMEMBER_FULL_CHUNKS;
		plan.sever_count = q->total_non_torso_parts;
		plan.clamp_overkill = 0;
	}
	return plan;
}

qr_gore_sound_kind_t QR_Monster_ResolveInitialKillSound (int allow_gib, int sever_count, int limb_severed)
{
	if (allow_gib != 0 && sever_count > 0 && limb_severed != 0)
		return QR_GORE_SOUND_ORIGINAL_GIB;
	return QR_GORE_SOUND_NONE;
}

qr_gore_sound_kind_t QR_Monster_ResolvePostDeathSound (int is_crush_gib, int severed_or_retired)
{
	if (is_crush_gib != 0)
		return QR_GORE_SOUND_ORIGINAL_GIB;
	if (severed_or_retired != 0)
		return QR_GORE_SOUND_LIMB_SEVER;
	return QR_GORE_SOUND_NONE;
}

int QR_Monster_ShouldSuppressDeathGroan (int kill_mode, int sever_count)
{
	return (kill_mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL && sever_count > 0) ? 1 : 0;
}

static float QuakeWeaponImpulseScale (int weapon_class, void *user_data)
{
	(void)user_data;
	if (weapon_class == QR_WEAPON_SHOTGUN)
		return 0.375f;
	if (weapon_class == QR_WEAPON_SUPER_SHOTGUN)
		return 0.75f;
	return 1.0f;
}

static int QuakeComputeSeverCount (int weapon_class, float damage, uint32_t cut_seed, int is_large, int has_quad,
                                   int remaining_parts, void *user_data)
{
	(void)user_data;
	return QR_Monster_ComputeSeverCount (weapon_class, damage, cut_seed, is_large, has_quad, remaining_parts);
}

static uint32_t QuakeClassifyHit (int weapon_class, float damage, int has_quad, void *user_data)
{
	(void)user_data;
	uint32_t flags = 0u;
	if (weapon_class == QR_WEAPON_SUPER_NAILGUN)
		flags |= QR_PHYSICS_HIT_WALL_PIN;
	if (weapon_class == QR_WEAPON_ROCKET || weapon_class == QR_WEAPON_GRENADE ||
	    weapon_class == QR_WEAPON_MOD_EXPLOSIVE)
		flags |= QR_PHYSICS_HIT_EXPLOSION | QR_PHYSICS_HIT_HEAVY_SEVER;
	else if ((weapon_class == QR_WEAPON_SUPER_SHOTGUN && damage >= 20.0f) ||
	         (weapon_class == QR_WEAPON_LIGHTNING && damage >= 18.0f) ||
	         (has_quad != 0 && damage >= 20.0f) || damage >= 35.0f)
		flags |= QR_PHYSICS_HIT_HEAVY_SEVER;
	return flags;
}

void QR_PhysicsHost_FillCoreConfig (qr_physics_config_t *out_cfg)
{
	if (!out_cfg)
		return;
	*out_cfg = (qr_physics_config_t){0};
	out_cfg->meters_per_unit = QR_QUAKE_UNIT_IN_METERS;
	out_cfg->default_explosion_weapon_class = QR_WEAPON_ROCKET;
	out_cfg->weapon_impulse_scale = QuakeWeaponImpulseScale;
	out_cfg->compute_sever_count = QuakeComputeSeverCount;
	out_cfg->classify_hit = QuakeClassifyHit;
	out_cfg->user_data = NULL;
}

void QR_Rig_ApplyQuakeRules (qr_rig_t *rig, const char *model_name)
{
	QR_Rig_ApplyDefaultPartRules (rig);
	if (!rig || !rig->parts || !rig->bones || !model_name)
		return;
	if (QR_MonsterRules_MatchPattern ("*shambler*", model_name))
	{
		for (uint32_t p = 0u; p < rig->num_parts; p++)
		{
			if (rig->bones[rig->parts[p].bone_index].semantic_tag == QR_BONE_HEAD)
				rig->parts[p].severable = 0u;
		}
	}
}
