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

#include <ctype.h>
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
		"monster_shambler", "monster_shalrath", "monster_ogre*", "monster_hell_knight",
		"*shambler.*", "*shalrath.*", "*ogre.*", "*hknight.*", "*minotaur*", "*golem*",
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
