/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
*/

#include "quakedef.h"
#include "rt_weapons.h"
#include "rt_wpn_calib.h"
#include "rt_pkz.h"

#include <yaml.h>
#include <stdlib.h>

#define RT_WEAPONS_MAX 128

extern cvar_t rt_viewm_pos, rt_viewm_fovscale, rt_viewm_wide;

typedef struct
{
	char             name[64];
	rt_weapon_pose_t poses[RT_WEAPON_VARIANT_COUNT][2];
	qboolean         has_pose[RT_WEAPON_VARIANT_COUNT][2];
} rt_weapon_entry_t;

typedef struct
{
	const char      *name;
	rt_weapon_pose_t center;
	rt_weapon_pose_t right;
	qboolean         has_enhanced;
	rt_weapon_pose_t enhanced_center;
	rt_weapon_pose_t enhanced_right;
} rt_weapon_builtin_t;

static const rt_weapon_builtin_t rt_weapon_builtins[] = {
	{"v_axe",
	 {1.2000f, { 5.9800f,  8.5300f, -2.7900f}, { 5.560f, 0.000f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.2000f, 1.0000f},
	 {1.2000f, { 5.9800f,  8.5300f, -2.7900f}, { 5.560f, 0.000f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.2000f, 1.0000f},
	 true,
	 {1.0000f, { 0.0800f,  0.0000f, -0.2400f}, { 4.480f, 0.000f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.2000f, 1.0000f},
	 {1.0000f, { 0.0800f,  4.0000f, -0.2400f}, { 4.480f, 0.000f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.2000f, 1.0000f}},
	{"v_shot",
	 {2.0000f, { 4.0000f,  0.0000f, -4.0000f}, { 5.000f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.8000f, 1.0000f},
	 {2.0000f, { 1.8300f,  5.6600f, -3.0000f}, { 6.790f, -1.250f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.8000f, 1.0000f},
	 true,
	 {1.8000f, { 1.3500f,  0.0000f,  0.2400f}, { 6.280f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.8830f, 1.0000f},
	 {2.0000f, { 6.9300f,  5.3900f, -1.7300f}, { 5.000f, -0.540f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.8000f, 1.0000f}},
	{"v_shot2",
	 {2.0000f, { 4.7000f, -0.3200f, -5.0200f}, {10.400f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.7070f, 1.0000f},
	 {2.0000f, { 4.0600f,  3.8400f, -4.5400f}, {10.400f, -1.160f, -2.150f}, {0.0f, 0.0f, 0.0f}, 1.6740f, 1.0000f},
	 true,
	 {3.0000f, {-1.5200f,  0.0000f, -7.5700f}, { 9.500f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.6310f, 1.0000f},
	 {2.0000f, {-2.6300f,  3.8400f, -1.0400f}, {10.400f, -1.160f, -2.150f}, {0.0f, 0.0f, 0.0f}, 1.6300f, 1.0000f}},
	{"v_nail",
	 {1.5000f, { 1.6700f,  0.0000f,  1.1200f}, { 0.000f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.5000f, 1.0000f},
	 {1.5000f, { 1.6700f,  9.5700f,  0.4800f}, { 3.950f, -2.680f,  1.080f}, {0.0f, 0.0f, 0.0f}, 1.5000f, 1.0000f},
	 true,
	 {1.5000f, { 3.0000f,  1.2700f,  0.4000f}, { 6.450f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.5000f, 1.0000f},
	 {1.5000f, { 4.3900f, 11.9500f,  0.8100f}, { 4.660f, -1.950f,  1.080f}, {0.0f, 0.0f, 0.0f}, 1.5760f, 1.0000f}},
	{"v_nail2",
	 {1.7840f, {-4.3900f,  0.0000f, -1.5100f}, {-2.690f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.5000f, 1.0000f},
	 {1.7840f, {-1.6700f, 10.0500f,  0.4000f}, { 1.620f, -0.720f, -3.040f}, {0.0f, 0.0f, 0.0f}, 1.6200f, 1.0000f},
	 true,
	 {1.5000f, { 3.2700f,  0.0000f,  2.6400f}, { 0.000f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.8180f, 1.0000f},
	 {1.7840f, { 3.7500f,  9.2500f,  1.8300f}, { 1.620f, -0.720f, -3.040f}, {0.0f, 0.0f, 0.0f}, 1.6200f, 1.0000f}},
	{"v_rock",
	 {1.5000f, { 3.3500f,  0.0000f, -0.8000f}, { 0.000f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 2.0690f, 1.0000f},
	 {1.5000f, { 6.4500f,  8.6200f,  1.9100f}, { 0.720f, -2.330f, -1.080f}, {0.0f, 0.0f, 0.0f}, 2.5620f, 1.0000f},
	 true,
	 {1.9710f, { 7.4100f,  0.0000f, -8.0500f}, {-1.260f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.7500f, 1.0000f},
	 {1.5000f, { 4.5400f,  8.3000f,  1.9100f}, { 0.720f, -3.410f, -1.080f}, {0.0f, 0.0f, 0.0f}, 2.4300f, 1.0000f}},
	{"v_rock2",
	 {1.5000f, { 4.5500f,  3.6600f, -3.9000f}, { 1.790f,  0.540f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.5000f, 1.0000f},
	 {1.5000f, { 3.7500f, 12.9900f, -2.1500f}, { 6.270f,  5.200f, -1.080f}, {0.0f, 0.0f, 0.0f}, 1.7290f, 1.0000f},
	 true,
	 {1.5000f, { 1.8300f,  0.3300f, -3.9000f}, { 0.000f,  0.540f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.5000f, 1.0000f},
	 {1.5000f, {10.9200f, 10.2800f, -5.1800f}, { 7.710f,  5.200f, -1.080f}, {0.0f, 0.0f, 0.0f}, 2.0140f, 1.0000f}},
	{"v_light",
	 {1.5540f, {10.2800f,  1.4300f, -1.9100f}, { 5.000f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.7300f, 1.0000f},
	 {1.5540f, {10.2800f,  9.7300f, -1.4300f}, { 5.000f, -1.070f, -3.950f}, {0.0f, 0.0f, 0.0f}, 1.8400f, 1.0000f},
	 true,
	 {1.5000f, { 5.9800f,  0.0000f, -3.0000f}, { 5.000f,  0.000f,  0.000f}, {0.0f, 0.0f, 0.0f}, 1.8510f, 1.0000f},
	 {1.5540f, { 7.2500f,  9.2500f, -3.2700f}, { 6.080f, -1.790f, -3.950f}, {0.0f, 0.0f, 0.0f}, 1.9160f, 1.0000f}},
	{"v_shot3",
	 {1.25f, {1.5f, 0.0f, -0.5f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 {1.35f, {1.0f, 2.5f,  0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 false, {0}, {0}},
	{"v_plasma",
	 {1.15f, {0.0f, 0.0f,  0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 {1.25f, {0.0f, 2.5f,  0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 false, {0}, {0}},
	{"v_shadaxe*",
	 {1.05f, {0.0f, 0.0f,  0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 {1.10f, {0.0f, 1.5f,  0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 false, {0}, {0}},
	{"v_ghook",
	 {1.10f, {0.0f, 0.0f,  0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 {1.20f, {0.0f, 2.5f,  0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f},
	 false, {0}, {0}},
};

static rt_weapon_entry_t rt_weapons_table[RT_WEAPONS_MAX];
static int               rt_weapons_count;
static qboolean          rt_weapons_initialized;

int RT_WEAPONS_ModelVariant (const struct qmodel_s *model)
{
	if (!model || model->type != mod_alias || !model->extradata)
		return RT_WEAPON_VARIANT_CLASSIC;

	const aliashdr_t *hdr = (const aliashdr_t *)model->extradata;
	return (hdr->poseverttype != PV_QUAKE1) ? RT_WEAPON_VARIANT_ENHANCED : RT_WEAPON_VARIANT_CLASSIC;
}

static rt_weapon_entry_t *RT_Weapons_FindExact (const char *name)
{
	for (int i = 0; i < rt_weapons_count; i++)
	{
		if (q_strcasecmp (rt_weapons_table[i].name, name) == 0)
			return &rt_weapons_table[i];
	}
	return NULL;
}

static rt_weapon_entry_t *RT_Weapons_GetOrAdd (const char *name)
{
	if (!name || !name[0])
		return NULL;

	rt_weapon_entry_t *existing = RT_Weapons_FindExact (name);
	if (existing)
		return existing;

	if (rt_weapons_count >= RT_WEAPONS_MAX)
	{
		Con_Warning ("RT: qray.weapons.yaml entry limit (%d) reached, skipping '%s'\n", RT_WEAPONS_MAX, name);
		return NULL;
	}

	rt_weapon_entry_t *entry = &rt_weapons_table[rt_weapons_count++];
	*entry = (rt_weapon_entry_t){0};
	q_strlcpy (entry->name, name, sizeof (entry->name));
	for (int v = 0; v < RT_WEAPON_VARIANT_COUNT; v++)
	{
		entry->poses[v][0] = RT_WeaponPoseDefault (0);
		entry->poses[v][1] = RT_WeaponPoseDefault (1);
	}
	return entry;
}

static void RT_Weapons_SeedDefaults (void)
{
	rt_weapons_count = 0;
	for (size_t i = 0; i < countof (rt_weapon_builtins); i++)
	{
		rt_weapon_entry_t *entry = RT_Weapons_GetOrAdd (rt_weapon_builtins[i].name);
		if (!entry)
			continue;

		entry->poses[RT_WEAPON_VARIANT_CLASSIC][0] = rt_weapon_builtins[i].center;
		entry->poses[RT_WEAPON_VARIANT_CLASSIC][1] = rt_weapon_builtins[i].right;
		entry->has_pose[RT_WEAPON_VARIANT_CLASSIC][0] = true;
		entry->has_pose[RT_WEAPON_VARIANT_CLASSIC][1] = true;
		RT_WeaponPoseClamp (&entry->poses[RT_WEAPON_VARIANT_CLASSIC][0]);
		RT_WeaponPoseClamp (&entry->poses[RT_WEAPON_VARIANT_CLASSIC][1]);

		if (rt_weapon_builtins[i].has_enhanced)
		{
			entry->poses[RT_WEAPON_VARIANT_ENHANCED][0] = rt_weapon_builtins[i].enhanced_center;
			entry->poses[RT_WEAPON_VARIANT_ENHANCED][1] = rt_weapon_builtins[i].enhanced_right;
			entry->has_pose[RT_WEAPON_VARIANT_ENHANCED][0] = true;
			entry->has_pose[RT_WEAPON_VARIANT_ENHANCED][1] = true;
			RT_WeaponPoseClamp (&entry->poses[RT_WEAPON_VARIANT_ENHANCED][0]);
			RT_WeaponPoseClamp (&entry->poses[RT_WEAPON_VARIANT_ENHANCED][1]);
		}
	}
}

static const rt_weapon_builtin_t *RT_Weapons_FindBuiltin (const char *stem)
{
	int                        best_score = 0;
	const rt_weapon_builtin_t *best = NULL;

	for (size_t i = 0; i < countof (rt_weapon_builtins); i++)
	{
		const int score = RT_WeaponMatchScore (stem, rt_weapon_builtins[i].name);
		if (score > best_score)
		{
			best_score = score;
			best = &rt_weapon_builtins[i];
		}
	}
	return best;
}

static const rt_weapon_entry_t *RT_Weapons_FindBestEntryFor (const char *stem, int variant, int mode)
{
	int                      best_score = 0;
	const rt_weapon_entry_t *best = NULL;

	for (int i = 0; i < rt_weapons_count; i++)
	{
		if (!rt_weapons_table[i].has_pose[variant][mode])
			continue;
		const int score = RT_WeaponMatchScore (stem, rt_weapons_table[i].name);
		if (score > best_score)
		{
			best_score = score;
			best = &rt_weapons_table[i];
		}
	}
	return best;
}

rt_weapon_pose_t RT_WEAPONS_GetPose (const char *model_name, int pos_mode, int variant)
{
	const int mode = RT_WeaponNormalizeMode (pos_mode);
	const int var = RT_WeaponNormalizeVariant (variant);
	char      stem[64];

	RT_WeaponExtractStem (model_name, stem, sizeof (stem));
	if (stem[0] != '\0')
	{
		const rt_weapon_entry_t *entry = RT_Weapons_FindBestEntryFor (stem, var, mode);
		if (entry)
			return entry->poses[var][mode];

		if (var == RT_WEAPON_VARIANT_ENHANCED)
		{
			const rt_weapon_entry_t *classic = RT_Weapons_FindBestEntryFor (stem, RT_WEAPON_VARIANT_CLASSIC, mode);
			if (classic)
				return classic->poses[RT_WEAPON_VARIANT_CLASSIC][mode];
		}
	}

	return RT_WeaponPoseDefault (mode);
}

qboolean RT_WEAPONS_HasExplicitPose (const char *model_name, int pos_mode, int variant)
{
	const int mode = RT_WeaponNormalizeMode (pos_mode);
	const int var = RT_WeaponNormalizeVariant (variant);
	char      stem[64];

	RT_WeaponExtractStem (model_name, stem, sizeof (stem));
	if (stem[0] == '\0')
		return false;

	return RT_Weapons_FindBestEntryFor (stem, var, mode) != NULL ? true : false;
}

static void RT_Weapons_YamlScalar (const yaml_node_t *node, char *out, size_t out_size)
{
	out[0] = '\0';
	if (!node || node->type != YAML_SCALAR_NODE || !node->data.scalar.value)
		return;

	size_t len = node->data.scalar.length;
	if (len >= out_size)
		len = out_size - 1;
	for (size_t i = 0; i < len; i++)
		out[i] = (char)node->data.scalar.value[i];
	out[len] = '\0';
}

static void RT_Weapons_ParseVec3 (yaml_document_t *doc, yaml_node_t *node, float out[3])
{
	if (!node || node->type != YAML_SEQUENCE_NODE)
		return;

	int idx = 0;
	for (yaml_node_item_t *it = node->data.sequence.items.start;
	     it < node->data.sequence.items.top && idx < 3; it++, idx++)
	{
		char         buf[64];
		yaml_node_t *elem = yaml_document_get_node (doc, *it);
		RT_Weapons_YamlScalar (elem, buf, sizeof (buf));
		if (buf[0])
			out[idx] = (float)atof (buf);
	}
}

static void RT_Weapons_ParseFloat (yaml_node_t *vn, float *out)
{
	char val[64];
	RT_Weapons_YamlScalar (vn, val, sizeof (val));
	if (val[0])
		*out = (float)atof (val);
}

static void RT_Weapons_ParsePoseBlock (yaml_document_t *doc, yaml_node_t *node, int mode, rt_weapon_pose_t *pose)
{
	rt_weapon_pose_t parsed = RT_WeaponPoseDefault (mode);

	for (yaml_node_pair_t *p = node->data.mapping.pairs.start; p < node->data.mapping.pairs.top; p++)
	{
		char         key[64];
		yaml_node_t *kn = yaml_document_get_node (doc, p->key);
		yaml_node_t *vn = yaml_document_get_node (doc, p->value);
		RT_Weapons_YamlScalar (kn, key, sizeof (key));

		if (q_strcasecmp (key, "scale") == 0)
			RT_Weapons_ParseFloat (vn, &parsed.scale);
		else if (q_strcasecmp (key, "fov_scale") == 0 || q_strcasecmp (key, "viewmodel_fov_scale") == 0)
			RT_Weapons_ParseFloat (vn, &parsed.fov_scale);
		else if (q_strcasecmp (key, "wide") == 0 || q_strcasecmp (key, "viewmodel_wide") == 0)
			RT_Weapons_ParseFloat (vn, &parsed.wide);
		else if (q_strcasecmp (key, "offset") == 0)
			RT_Weapons_ParseVec3 (doc, vn, parsed.offset);
		else if (q_strcasecmp (key, "angles") == 0)
			RT_Weapons_ParseVec3 (doc, vn, parsed.angles);
		else if (q_strcasecmp (key, "muzzle_offset") == 0)
			RT_Weapons_ParseVec3 (doc, vn, parsed.muzzle_offset);
	}

	RT_WeaponPoseClamp (&parsed);
	*pose = parsed;
}

static void RT_Weapons_SetParsedPose (yaml_document_t *doc, yaml_node_t *node, rt_weapon_entry_t *entry,
                                      int variant, int mode)
{
	if (!node || node->type != YAML_MAPPING_NODE)
		return;
	RT_Weapons_ParsePoseBlock (doc, node, mode, &entry->poses[variant][mode]);
	entry->has_pose[variant][mode] = true;
}

static qboolean RT_Weapons_IsVariantMapping (yaml_document_t *doc, yaml_node_t *node)
{
	if (!node || node->type != YAML_MAPPING_NODE)
		return false;

	for (yaml_node_pair_t *p = node->data.mapping.pairs.start; p < node->data.mapping.pairs.top; p++)
	{
		char         key[64];
		yaml_node_t *kn = yaml_document_get_node (doc, p->key);
		yaml_node_t *vn = yaml_document_get_node (doc, p->value);
		RT_Weapons_YamlScalar (kn, key, sizeof (key));
		if (vn && vn->type == YAML_MAPPING_NODE &&
		    (q_strcasecmp (key, "classic") == 0 || q_strcasecmp (key, "modern") == 0 ||
		     q_strcasecmp (key, "center") == 0 || q_strcasecmp (key, "right") == 0))
			return true;
	}
	return false;
}

static void RT_Weapons_ParseVariantBlock (yaml_document_t *doc, yaml_node_t *node, rt_weapon_entry_t *entry, int variant)
{
	if (!node || node->type != YAML_MAPPING_NODE)
		return;

	for (yaml_node_pair_t *p = node->data.mapping.pairs.start; p < node->data.mapping.pairs.top; p++)
	{
		char         key[64];
		yaml_node_t *kn = yaml_document_get_node (doc, p->key);
		yaml_node_t *vn = yaml_document_get_node (doc, p->value);
		RT_Weapons_YamlScalar (kn, key, sizeof (key));

		if (q_strcasecmp (key, "classic") == 0 || q_strcasecmp (key, "center") == 0)
			RT_Weapons_SetParsedPose (doc, vn, entry, variant, 0);
		else if (q_strcasecmp (key, "modern") == 0 || q_strcasecmp (key, "right") == 0)
			RT_Weapons_SetParsedPose (doc, vn, entry, variant, 1);
	}
}

static qboolean RT_Weapons_ParseWeaponNode (yaml_document_t *doc, const char *wname, yaml_node_t *wv)
{
	rt_weapon_entry_t *entry = RT_Weapons_GetOrAdd (wname);
	if (!entry)
		return false;

	for (yaml_node_pair_t *mp = wv->data.mapping.pairs.start; mp < wv->data.mapping.pairs.top; mp++)
	{
		char         mkey[64];
		yaml_node_t *mk = yaml_document_get_node (doc, mp->key);
		yaml_node_t *mv = yaml_document_get_node (doc, mp->value);
		RT_Weapons_YamlScalar (mk, mkey, sizeof (mkey));

		if (q_strcasecmp (mkey, "classic") == 0)
		{
			if (RT_Weapons_IsVariantMapping (doc, mv))
				RT_Weapons_ParseVariantBlock (doc, mv, entry, RT_WEAPON_VARIANT_CLASSIC);
			else
				RT_Weapons_SetParsedPose (doc, mv, entry, RT_WEAPON_VARIANT_CLASSIC, 0);
		}
		else if (q_strcasecmp (mkey, "center") == 0)
			RT_Weapons_SetParsedPose (doc, mv, entry, RT_WEAPON_VARIANT_CLASSIC, 0);
		else if (q_strcasecmp (mkey, "modern") == 0 || q_strcasecmp (mkey, "right") == 0)
			RT_Weapons_SetParsedPose (doc, mv, entry, RT_WEAPON_VARIANT_CLASSIC, 1);
		else if (q_strcasecmp (mkey, "enhanced") == 0)
			RT_Weapons_ParseVariantBlock (doc, mv, entry, RT_WEAPON_VARIANT_ENHANCED);
		else if (q_strcasecmp (mkey, "enhanced_classic") == 0 || q_strcasecmp (mkey, "enhanced_center") == 0)
			RT_Weapons_SetParsedPose (doc, mv, entry, RT_WEAPON_VARIANT_ENHANCED, 0);
		else if (q_strcasecmp (mkey, "enhanced_modern") == 0 || q_strcasecmp (mkey, "enhanced_right") == 0)
			RT_Weapons_SetParsedPose (doc, mv, entry, RT_WEAPON_VARIANT_ENHANCED, 1);
	}
	return true;
}

static int RT_Weapons_ParseMappingRoot (yaml_document_t *document, yaml_node_t *root)
{
	int loaded = 0;

	if (!root || root->type != YAML_MAPPING_NODE)
		return 0;

	for (yaml_node_pair_t *rp = root->data.mapping.pairs.start; rp < root->data.mapping.pairs.top; rp++)
	{
		char         rkey[64];
		yaml_node_t *rk = yaml_document_get_node (document, rp->key);
		yaml_node_t *rv = yaml_document_get_node (document, rp->value);
		RT_Weapons_YamlScalar (rk, rkey, sizeof (rkey));
		if (q_strcasecmp (rkey, "qray_weapons") != 0 || !rv || rv->type != YAML_MAPPING_NODE)
			continue;

		for (yaml_node_pair_t *wp = rv->data.mapping.pairs.start; wp < rv->data.mapping.pairs.top; wp++)
		{
			char         wname[64];
			yaml_node_t *wk = yaml_document_get_node (document, wp->key);
			yaml_node_t *wv = yaml_document_get_node (document, wp->value);
			RT_Weapons_YamlScalar (wk, wname, sizeof (wname));
			if (wname[0] && wv && wv->type == YAML_MAPPING_NODE && RT_Weapons_ParseWeaponNode (document, wname, wv))
				loaded++;
		}
	}

	return loaded;
}

static int RT_Weapons_ParseText (const char *buf, int len)
{
	yaml_parser_t   parser;
	yaml_document_t document;

	if (!buf || len <= 0)
		return 0;

	if (!yaml_parser_initialize (&parser))
		return 0;

	yaml_parser_set_input_string (&parser, (const unsigned char *)buf, (size_t)len);
	if (!yaml_parser_load (&parser, &document))
	{
		Con_Warning ("RT: failed to parse qray.weapons.yaml: %s\n",
		             parser.problem ? parser.problem : "syntax error");
		yaml_parser_delete (&parser);
		return 0;
	}

	const int loaded = RT_Weapons_ParseMappingRoot (&document, yaml_document_get_root_node (&document));
	yaml_document_delete (&document);
	yaml_parser_delete (&parser);
	return loaded;
}

static void RT_Weapons_LoadFileIfPresent (const char *path)
{
	if (Sys_FileTime (path) == -1)
		return;

	FILE *f = fopen (path, "rb");
	if (!f)
		return;

	if (fseek (f, 0, SEEK_END) != 0)
	{
		fclose (f);
		return;
	}
	const long sz = ftell (f);
	if (sz <= 0 || sz > 2 * 1024 * 1024 || fseek (f, 0, SEEK_SET) != 0)
	{
		fclose (f);
		return;
	}

	char        *buf = (char *)Mem_Alloc ((size_t)sz + 1);
	const size_t got = fread (buf, 1, (size_t)sz, f);
	fclose (f);
	buf[got] = '\0';

	const int loaded = RT_Weapons_ParseText (buf, (int)got);
	Mem_Free (buf);

	if (loaded > 0)
		Con_Printf ("RT: loaded %d weapon pose(s) from %s\n", loaded, path);
}

static searchpath_t **RT_Weapons_BuildSearchpathOrder (int *out_count)
{
	searchpath_t  *s;
	int            total = 0;
	int            idx = 0;
	int            i = 0;
	int            out = 0;
	searchpath_t **rev;
	searchpath_t **prec;

	*out_count = 0;
	for (s = com_searchpaths; s; s = s->next)
		total++;
	if (total <= 0)
		return NULL;

	rev = (searchpath_t **)Mem_Alloc ((size_t)total * sizeof (void *));
	prec = (searchpath_t **)Mem_Alloc ((size_t)total * sizeof (void *));
	for (s = com_searchpaths; s; s = s->next)
		rev[total - 1 - idx++] = s;

	while (i < total)
	{
		if (!rev[i]->pack && !rev[i]->rt_pkz)
		{
			int j = i + 1;
			while (j < total && (rev[j]->pack || rev[j]->rt_pkz))
				j++;
			for (int k = i + 1; k < j; k++)
				prec[out++] = rev[k];
			prec[out++] = rev[i];
			i = j;
		}
		else
		{
			prec[out++] = rev[i++];
		}
	}

	Mem_Free ((void *)rev);
	*out_count = out;
	return prec;
}

void RT_WEAPONS_Reload (void)
{
	int            count = 0;
	searchpath_t **prec;

	RT_Weapons_SeedDefaults ();

	prec = RT_Weapons_BuildSearchpathOrder (&count);
	for (int i = 0; i < count; i++)
	{
		searchpath_t *s = prec[i];
		if (s->rt_pkz)
		{
			int   len = 0;
			byte *buf = RT_PKZ_LoadFile (s->rt_pkz, "qray.weapons.yaml", &len);
			if (buf)
			{
				const int loaded = RT_Weapons_ParseText ((const char *)buf, len);
				if (loaded > 0)
					Con_Printf ("RT: loaded %d weapon pose(s) from qray.weapons.yaml\n", loaded);
				Mem_Free (buf);
			}
		}
		else if (s->filename[0] && (!com_gamedir[0] || !COM_PathMatches (s->filename, com_gamedir)))
		{
			char path[MAX_OSPATH];
			q_snprintf (path, sizeof (path), "%s/qray.weapons.yaml", s->filename);
			RT_Weapons_LoadFileIfPresent (path);
		}
	}
	if (prec)
		Mem_Free ((void *)prec);

	if (com_gamedir[0])
	{
		char path[MAX_OSPATH];
		q_snprintf (path, sizeof (path), "%s/qray.weapons.yaml", com_gamedir);
		RT_Weapons_LoadFileIfPresent (path);
	}
}

static rt_weapon_entry_t *RT_Weapons_EnsureNamedEntry (const char *name, char *out_stem, size_t stem_size)
{
	char stem[64];
	RT_WeaponExtractStem (name, stem, sizeof (stem));
	if (stem[0] == '\0')
		return NULL;

	if (out_stem && stem_size > 0)
		q_strlcpy (out_stem, stem, stem_size);

	rt_weapon_entry_t *exact = RT_Weapons_FindExact (stem);
	if (exact)
		return exact;

	const rt_weapon_pose_t cur_center = RT_WEAPONS_GetPose (name, 0, RT_WEAPON_VARIANT_CLASSIC);
	const rt_weapon_pose_t cur_right = RT_WEAPONS_GetPose (name, 1, RT_WEAPON_VARIANT_CLASSIC);
	rt_weapon_entry_t     *created = RT_Weapons_GetOrAdd (stem);
	if (!created)
		return NULL;

	created->poses[RT_WEAPON_VARIANT_CLASSIC][0] = cur_center;
	created->poses[RT_WEAPON_VARIANT_CLASSIC][1] = cur_right;
	created->has_pose[RT_WEAPON_VARIANT_CLASSIC][0] = true;
	created->has_pose[RT_WEAPON_VARIANT_CLASSIC][1] = true;
	return created;
}

static rt_weapon_entry_t *RT_Weapons_EnsureHeldEntry (int *out_mode, int *out_variant, char *out_stem, size_t stem_size)
{
	const int mode = RT_WeaponNormalizeMode (CVAR_TO_INT32 (rt_viewm_pos));
	if (out_mode)
		*out_mode = mode;

	if (!cl.viewent.model || !cl.viewent.model->name[0])
	{
		if (out_variant)
			*out_variant = RT_WEAPON_VARIANT_CLASSIC;
		Con_Printf ("rt_wpn: no active viewmodel\n");
		return NULL;
	}

	const int variant = RT_WEAPONS_ModelVariant (cl.viewent.model);
	if (out_variant)
		*out_variant = variant;

	rt_weapon_entry_t *entry = RT_Weapons_EnsureNamedEntry (cl.viewent.model->name, out_stem, stem_size);
	if (!entry)
	{
		Con_Printf ("rt_wpn: invalid viewmodel name\n");
		return NULL;
	}

	if (!entry->has_pose[variant][mode])
		entry->poses[variant][mode] = RT_WEAPONS_GetPose (cl.viewent.model->name, mode, variant);
	return entry;
}

int RT_WEAPONS_EntryCount (void)
{
	return rt_weapons_count;
}

const char *RT_WEAPONS_EntryName (int index)
{
	if (index < 0 || index >= rt_weapons_count)
		return NULL;
	return rt_weapons_table[index].name;
}

qboolean RT_WEAPONS_SetPose (const char *name, int pos_mode, int variant, const rt_weapon_pose_t *pose)
{
	if (!name || !name[0] || !pose)
		return false;

	const int          mode = RT_WeaponNormalizeMode (pos_mode);
	const int          var = RT_WeaponNormalizeVariant (variant);
	rt_weapon_entry_t *entry = RT_Weapons_EnsureNamedEntry (name, NULL, 0);
	if (!entry)
		return false;

	entry->poses[var][mode] = *pose;
	entry->has_pose[var][mode] = true;
	RT_WeaponPoseClamp (&entry->poses[var][mode]);
	return true;
}

qboolean RT_WEAPONS_ResetPose (const char *name, int pos_mode, int variant)
{
	if (!name || !name[0])
		return false;

	const int          mode = RT_WeaponNormalizeMode (pos_mode);
	const int          var = RT_WeaponNormalizeVariant (variant);
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureNamedEntry (name, stem, sizeof (stem));
	if (!entry)
		return false;

	const rt_weapon_builtin_t *builtin = RT_Weapons_FindBuiltin (stem);
	if (builtin && var == RT_WEAPON_VARIANT_ENHANCED)
		entry->poses[var][mode] = builtin->has_enhanced
		                              ? ((mode == 1) ? builtin->enhanced_right : builtin->enhanced_center)
		                              : RT_WeaponPoseDefault (mode);
	else if (builtin)
		entry->poses[var][mode] = (mode == 1) ? builtin->right : builtin->center;
	else
		entry->poses[var][mode] = RT_WeaponPoseDefault (mode);

	entry->has_pose[var][mode] = true;
	RT_WeaponPoseClamp (&entry->poses[var][mode]);
	return true;
}

qboolean RT_WEAPONS_CopyPose (const char *name, int dst_mode, int dst_variant, int src_mode, int src_variant)
{
	if (!name || !name[0])
		return false;

	const int              dst_m = RT_WeaponNormalizeMode (dst_mode);
	const int              dst_v = RT_WeaponNormalizeVariant (dst_variant);
	const int              src_m = RT_WeaponNormalizeMode (src_mode);
	const int              src_v = RT_WeaponNormalizeVariant (src_variant);
	const rt_weapon_pose_t src_pose = RT_WEAPONS_GetPose (name, src_m, src_v);
	rt_weapon_entry_t     *entry = RT_Weapons_EnsureNamedEntry (name, NULL, 0);
	if (!entry)
		return false;

	entry->poses[dst_v][dst_m] = src_pose;
	entry->has_pose[dst_v][dst_m] = true;
	RT_WeaponPoseClamp (&entry->poses[dst_v][dst_m]);
	return true;
}

static void RT_Weapons_PrintPose (const char *stem, int mode, int variant, const rt_weapon_pose_t *p)
{
	Con_Printf ("rt_wpn [%s] (%s, %s): scale=%.3f offset=[%.3f %.3f %.3f] angles=[%.2f %.2f %.2f] muzzle=[%.3f %.3f %.3f]",
	            stem, RT_WeaponModeName (mode), RT_WeaponVariantName (variant), p->scale,
	            p->offset[0], p->offset[1], p->offset[2],
	            p->angles[0], p->angles[1], p->angles[2],
	            p->muzzle_offset[0], p->muzzle_offset[1], p->muzzle_offset[2]);
	if (p->fov_scale > 0.0f || p->wide > 0.0f)
		Con_Printf (" fov=%.3f wide=%.3f", p->fov_scale, p->wide);
	Con_Printf ("\n");
}

static void RT_Weapons_CommitHeldPose (const char *stem, int mode, int variant, rt_weapon_entry_t *entry)
{
	entry->has_pose[variant][mode] = true;
	RT_WeaponPoseClamp (&entry->poses[variant][mode]);
	RT_Weapons_PrintPose (stem, mode, variant, &entry->poses[variant][mode]);
}

static void RT_Weapons_Info_f (void)
{
	if (!cl.viewent.model || !cl.viewent.model->name[0])
	{
		Con_Printf ("rt_wpn: no active viewmodel (gamedir: %s/qray.weapons.yaml)\n", com_gamedir);
		return;
	}

	const int              mode = RT_WeaponNormalizeMode (CVAR_TO_INT32 (rt_viewm_pos));
	const int              variant = RT_WEAPONS_ModelVariant (cl.viewent.model);
	char                   stem[64];
	const rt_weapon_pose_t p = RT_WEAPONS_GetPose (cl.viewent.model->name, mode, variant);
	RT_WeaponExtractStem (cl.viewent.model->name, stem, sizeof (stem));
	RT_Weapons_PrintPose (stem, mode, variant, &p);
	Con_Printf ("  save target: %s/qray.weapons.yaml\n", com_gamedir);
}

static void RT_Weapons_Scale_f (void)
{
	if (Cmd_Argc () < 2)
	{
		Con_Printf ("usage: rt_wpn_scale <uniform_scale>\n");
		return;
	}
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	entry->poses[variant][mode].scale = (float)atof (Cmd_Argv (1));
	RT_Weapons_CommitHeldPose (stem, mode, variant, entry);
}

static void RT_Weapons_Offset_f (void)
{
	if (Cmd_Argc () < 4)
	{
		Con_Printf ("usage: rt_wpn_offset <forward> <right> <up>\n");
		return;
	}
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	entry->poses[variant][mode].offset[0] = (float)atof (Cmd_Argv (1));
	entry->poses[variant][mode].offset[1] = (float)atof (Cmd_Argv (2));
	entry->poses[variant][mode].offset[2] = (float)atof (Cmd_Argv (3));
	RT_Weapons_CommitHeldPose (stem, mode, variant, entry);
}

static void RT_Weapons_Angles_f (void)
{
	if (Cmd_Argc () < 4)
	{
		Con_Printf ("usage: rt_wpn_angles <pitch> <yaw> <roll>\n");
		return;
	}
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	entry->poses[variant][mode].angles[0] = (float)atof (Cmd_Argv (1));
	entry->poses[variant][mode].angles[1] = (float)atof (Cmd_Argv (2));
	entry->poses[variant][mode].angles[2] = (float)atof (Cmd_Argv (3));
	RT_Weapons_CommitHeldPose (stem, mode, variant, entry);
}

static void RT_Weapons_Muzzle_f (void)
{
	if (Cmd_Argc () < 4)
	{
		Con_Printf ("usage: rt_wpn_muzzle <forward> <right> <up>\n");
		return;
	}
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	entry->poses[variant][mode].muzzle_offset[0] = (float)atof (Cmd_Argv (1));
	entry->poses[variant][mode].muzzle_offset[1] = (float)atof (Cmd_Argv (2));
	entry->poses[variant][mode].muzzle_offset[2] = (float)atof (Cmd_Argv (3));
	RT_Weapons_CommitHeldPose (stem, mode, variant, entry);
}

static void RT_Weapons_Fov_f (void)
{
	if (Cmd_Argc () < 2)
	{
		Con_Printf ("usage: rt_wpn_fov <fov_scale|0> [wide|0]\n");
		return;
	}
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	entry->poses[variant][mode].fov_scale = (float)atof (Cmd_Argv (1));
	if (Cmd_Argc () >= 3)
		entry->poses[variant][mode].wide = (float)atof (Cmd_Argv (2));
	RT_Weapons_CommitHeldPose (stem, mode, variant, entry);
}

enum
{
	WPN_NUDGE_NONE = 0,
	WPN_NUDGE_SCALE,
	WPN_NUDGE_OFF_X,
	WPN_NUDGE_OFF_Y,
	WPN_NUDGE_OFF_Z,
	WPN_NUDGE_PITCH,
	WPN_NUDGE_YAW,
	WPN_NUDGE_ROLL,
	WPN_NUDGE_MUZ_X,
	WPN_NUDGE_MUZ_Y,
	WPN_NUDGE_MUZ_Z,
	WPN_NUDGE_FOV,
	WPN_NUDGE_WIDE,
};

static int RT_Weapons_ResolveNudgeField (const char *axis)
{
	static const struct
	{
		const char *name;
		int         field;
	} kNudgeMap[] = {
		{"scale",     WPN_NUDGE_SCALE},
		{"x",         WPN_NUDGE_OFF_X},
		{"fwd",       WPN_NUDGE_OFF_X},
		{"forward",   WPN_NUDGE_OFF_X},
		{"y",         WPN_NUDGE_OFF_Y},
		{"right",     WPN_NUDGE_OFF_Y},
		{"z",         WPN_NUDGE_OFF_Z},
		{"up",        WPN_NUDGE_OFF_Z},
		{"pitch",     WPN_NUDGE_PITCH},
		{"yaw",       WPN_NUDGE_YAW},
		{"roll",      WPN_NUDGE_ROLL},
		{"mx",        WPN_NUDGE_MUZ_X},
		{"my",        WPN_NUDGE_MUZ_Y},
		{"mz",        WPN_NUDGE_MUZ_Z},
		{"fov",       WPN_NUDGE_FOV},
		{"fov_scale", WPN_NUDGE_FOV},
		{"wide",      WPN_NUDGE_WIDE},
	};

	for (size_t i = 0; i < countof (kNudgeMap); i++)
	{
		if (q_strcasecmp (axis, kNudgeMap[i].name) == 0)
			return kNudgeMap[i].field;
	}
	return WPN_NUDGE_NONE;
}

static qboolean RT_Weapons_ApplyNudgeField (rt_weapon_pose_t *p, int field, float delta)
{
	switch (field)
	{
	case WPN_NUDGE_SCALE: p->scale += delta; return true;
	case WPN_NUDGE_OFF_X: p->offset[0] += delta; return true;
	case WPN_NUDGE_OFF_Y: p->offset[1] += delta; return true;
	case WPN_NUDGE_OFF_Z: p->offset[2] += delta; return true;
	case WPN_NUDGE_PITCH: p->angles[0] += delta; return true;
	case WPN_NUDGE_YAW:   p->angles[1] += delta; return true;
	case WPN_NUDGE_ROLL:  p->angles[2] += delta; return true;
	case WPN_NUDGE_MUZ_X: p->muzzle_offset[0] += delta; return true;
	case WPN_NUDGE_MUZ_Y: p->muzzle_offset[1] += delta; return true;
	case WPN_NUDGE_MUZ_Z: p->muzzle_offset[2] += delta; return true;
	case WPN_NUDGE_FOV:
		p->fov_scale = RT_WeaponEffectiveFovScale (p->fov_scale, CVAR_TO_FLOAT (rt_viewm_fovscale)) + delta;
		return true;
	case WPN_NUDGE_WIDE:
		p->wide = RT_WeaponEffectiveWide (p->wide, CVAR_TO_FLOAT (rt_viewm_wide)) + delta;
		return true;
	default:
		return false;
	}
}

static void RT_Weapons_Nudge_f (void)
{
	if (Cmd_Argc () < 3)
	{
		Con_Printf ("usage: rt_wpn_nudge <scale|x|y|z|pitch|yaw|roll|mx|my|mz|fov|wide> <delta>\n");
		return;
	}
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	const char *axis = Cmd_Argv (1);
	const float delta = (float)atof (Cmd_Argv (2));
	const int   field = RT_Weapons_ResolveNudgeField (axis);
	if (!RT_Weapons_ApplyNudgeField (&entry->poses[variant][mode], field, delta))
	{
		Con_Printf ("rt_wpn_nudge: unknown field '%s'\n", axis);
		return;
	}

	RT_Weapons_CommitHeldPose (stem, mode, variant, entry);
}

static void RT_Weapons_Copy_f (void)
{
	if (Cmd_Argc () < 2)
	{
		Con_Printf ("usage: rt_wpn_copy <classic|modern|mdl|enhanced>\n");
		return;
	}
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	int         src_mode = mode;
	int         src_variant = variant;
	const char *arg = Cmd_Argv (1);
	if (q_strcasecmp (arg, "classic") == 0 || q_strcasecmp (arg, "center") == 0)
		src_mode = 0;
	else if (q_strcasecmp (arg, "modern") == 0 || q_strcasecmp (arg, "right") == 0)
		src_mode = 1;
	else if (q_strcasecmp (arg, "mdl") == 0)
		src_variant = RT_WEAPON_VARIANT_CLASSIC;
	else if (q_strcasecmp (arg, "enhanced") == 0)
		src_variant = RT_WEAPON_VARIANT_ENHANCED;
	else
	{
		Con_Printf ("rt_wpn_copy: source must be 'classic', 'modern', 'mdl' or 'enhanced'\n");
		return;
	}

	RT_WEAPONS_CopyPose (stem, mode, variant, src_mode, src_variant);
	RT_Weapons_PrintPose (stem, mode, variant, &entry->poses[variant][mode]);
}

static void RT_Weapons_Reset_f (void)
{
	int                mode = 0;
	int                variant = RT_WEAPON_VARIANT_CLASSIC;
	char               stem[64];
	rt_weapon_entry_t *entry = RT_Weapons_EnsureHeldEntry (&mode, &variant, stem, sizeof (stem));
	if (!entry)
		return;

	RT_WEAPONS_ResetPose (stem, mode, variant);
	RT_Weapons_PrintPose (stem, mode, variant, &entry->poses[variant][mode]);
}

static void RT_Weapons_WriteVec3Yaml (FILE *f, const char *indent, const char *key, int prec, const float v[3])
{
	char line[256];
	char vals[128];

	q_snprintf (vals, sizeof (vals), "%.*f, %.*f, %.*f", prec, v[0], prec, v[1], prec, v[2]);
	q_snprintf (line, sizeof (line), "%s  %s: [%s]\n", indent, key, vals);
	fputs (line, f);
}

static void RT_Weapons_WriteScalarYaml (FILE *f, const char *indent, const char *key, float val)
{
	char line[256];

	q_snprintf (line, sizeof (line), "%s  %s: %.4f\n", indent, key, val);
	fputs (line, f);
}

static void RT_Weapons_WritePoseYaml (FILE *f, const char *indent, const char *label, const rt_weapon_pose_t *p)
{
	char line[256];

	q_snprintf (line, sizeof (line), "%s%s:\n", indent, label);
	fputs (line, f);
	RT_Weapons_WriteScalarYaml (f, indent, "scale", p->scale);
	RT_Weapons_WriteVec3Yaml (f, indent, "offset", 4, p->offset);
	RT_Weapons_WriteVec3Yaml (f, indent, "angles", 3, p->angles);
	if (p->fov_scale > 0.0f)
		RT_Weapons_WriteScalarYaml (f, indent, "fov_scale", p->fov_scale);
	if (p->wide > 0.0f)
		RT_Weapons_WriteScalarYaml (f, indent, "wide", p->wide);
	if (p->muzzle_offset[0] != 0.0f || p->muzzle_offset[1] != 0.0f || p->muzzle_offset[2] != 0.0f)
		RT_Weapons_WriteVec3Yaml (f, indent, "muzzle_offset", 4, p->muzzle_offset);
}

static void RT_Weapons_WriteEntryYaml (FILE *f, const rt_weapon_entry_t *e)
{
	char line[128];

	q_snprintf (line, sizeof (line), "  %s:\n", e->name);
	fputs (line, f);
	if (e->has_pose[RT_WEAPON_VARIANT_CLASSIC][0])
		RT_Weapons_WritePoseYaml (f, "    ", "classic", &e->poses[RT_WEAPON_VARIANT_CLASSIC][0]);
	if (e->has_pose[RT_WEAPON_VARIANT_CLASSIC][1])
		RT_Weapons_WritePoseYaml (f, "    ", "modern", &e->poses[RT_WEAPON_VARIANT_CLASSIC][1]);
	if (e->has_pose[RT_WEAPON_VARIANT_ENHANCED][0] || e->has_pose[RT_WEAPON_VARIANT_ENHANCED][1])
	{
		fputs ("    enhanced:\n", f);
		if (e->has_pose[RT_WEAPON_VARIANT_ENHANCED][0])
			RT_Weapons_WritePoseYaml (f, "      ", "classic", &e->poses[RT_WEAPON_VARIANT_ENHANCED][0]);
		if (e->has_pose[RT_WEAPON_VARIANT_ENHANCED][1])
			RT_Weapons_WritePoseYaml (f, "      ", "modern", &e->poses[RT_WEAPON_VARIANT_ENHANCED][1]);
	}
}

qboolean RT_WEAPONS_SaveFile (char *out_path, size_t out_path_size)
{
	if (!com_gamedir[0])
	{
		Con_Printf ("rt_wpn_save: no active gamedir\n");
		return false;
	}

	char path[MAX_OSPATH];
	q_snprintf (path, sizeof (path), "%s/qray.weapons.yaml", com_gamedir);
	if (out_path && out_path_size > 0)
		q_strlcpy (out_path, path, out_path_size);

	FILE *f = fopen (path, "wb");
	if (!f)
	{
		Con_Warning ("rt_wpn_save: cannot open %s for writing\n", path);
		return false;
	}

	fputs ("# QuakeRay per-weapon viewmodel calibration\n"
	       "#   classic / modern: classic (.mdl) centered/modern poses (and fallback for enhanced if omitted)\n"
	       "#   enhanced.classic / enhanced.modern: optional enhanced (.md5mesh/.md3) poses\n"
	       "#   scale: uniform 3D scale\n"
	       "#   offset: [forward, right, up] in unscaled Quake units\n"
	       "#   angles: [pitch, yaw, roll] in degrees (+yaw turns barrel right, +pitch tilts up)\n"
	       "#   fov_scale / wide: optional per-weapon projection overrides (omitted = inherit global cvars)\n"
	       "#   muzzle_offset: [forward, right, up] visual projectile/lightning tweak in modern mode\n\n"
	       "qray_weapons:\n",
	       f);

	for (int i = 0; i < rt_weapons_count; i++)
		RT_Weapons_WriteEntryYaml (f, &rt_weapons_table[i]);

	fclose (f);
	Con_Printf ("RT: saved %d weapon entries to %s\n", rt_weapons_count, path);
	return true;
}

static void RT_Weapons_Save_f (void)
{
	RT_WEAPONS_SaveFile (NULL, 0);
}

static void RT_Weapons_Reload_f (void)
{
	RT_WEAPONS_Reload ();
	Con_Printf ("RT: reloaded qray.weapons.yaml (%d entries)\n", rt_weapons_count);
}

void RT_WEAPONS_Init (void)
{
	if (rt_weapons_initialized)
		return;
	rt_weapons_initialized = true;

	RT_WEAPONS_Reload ();

	Cmd_AddCommand ("rt_wpn_info", RT_Weapons_Info_f);
	Cmd_AddCommand ("rt_wpn_scale", RT_Weapons_Scale_f);
	Cmd_AddCommand ("rt_wpn_offset", RT_Weapons_Offset_f);
	Cmd_AddCommand ("rt_wpn_angles", RT_Weapons_Angles_f);
	Cmd_AddCommand ("rt_wpn_muzzle", RT_Weapons_Muzzle_f);
	Cmd_AddCommand ("rt_wpn_fov", RT_Weapons_Fov_f);
	Cmd_AddCommand ("rt_wpn_nudge", RT_Weapons_Nudge_f);
	Cmd_AddCommand ("rt_wpn_copy", RT_Weapons_Copy_f);
	Cmd_AddCommand ("rt_wpn_reset", RT_Weapons_Reset_f);
	Cmd_AddCommand ("rt_wpn_save", RT_Weapons_Save_f);
	Cmd_AddCommand ("rt_wpn_reload", RT_Weapons_Reload_f);
}

void RT_WEAPONS_Shutdown (void)
{
	RT_WpnCalib_Close ();
	rt_weapons_initialized = false;
	rt_weapons_count = 0;
}
