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

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum qr_monster_tier_e
{
	QR_MONSTER_TIER_SMALL = 0,
	QR_MONSTER_TIER_MEDIUM = 1,
	QR_MONSTER_TIER_LARGE = 2
} qr_monster_tier_t;

void QR_MonsterRules_InitDefaults (void);
int  QR_MonsterRules_LoadYamlBuffer (const char *yaml_text, size_t len);
void QR_MonsterRules_Shutdown (void);

int QR_MonsterRules_MatchPattern (const char *pattern, const char *text);
int QR_Monster_IsExcludedBoss (const char *model_name, const char *classname, int has_bossflag);
int QR_Model_CanUseRagdoll (const char *model_name, int model_flags);
qr_monster_tier_t QR_Monster_GetTier (const char *model_name, const char *classname, float *out_total_mass_kg);

#ifdef __cplusplus
}
#endif

#endif // QR_MONSTER_RULES_H
