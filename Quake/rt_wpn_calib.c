/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
*/

// rt_wpn_calib.c -- temporary devmode ImGui calibrator for per-weapon viewmodel tuning.
// Threading model: the main thread snapshots state in RT_WpnCalib_DrainActions
// before Tasks_Submit, and SCR_DrawGUI reads the snapshot and writes only pending
// actions for the next frame's drain.

#include "quakedef.h"
#include "glquake.h"
#include "rt_wpn_calib.h"
#include "rt_weapons.h"
#include "qr_gui.h"
#include "keys.h"
#include "console.h"
#include "input.h"

#include "SDL.h"

#include <stdlib.h>

#define WPNCALIB_MAX_STEMS   128
#define WPNCALIB_DEFAULT_FOV 1.2f
#define WPNCALIB_DEFAULT_WID 1.05f

extern cvar_t rt_viewm_pos;
extern cvar_t rt_viewm_fovscale;
extern cvar_t rt_viewm_wide;
extern cvar_t r_enhancedmodels;

typedef struct
{
	char             stems[WPNCALIB_MAX_STEMS][64];
	const char      *stem_ptrs[WPNCALIB_MAX_STEMS];
	int              stem_count;
	int              selected_idx;
	int              pos_mode;
	int              enhanced_models;
	int              active_variant;
	qboolean         model_loaded;
	qboolean         has_explicit_pose;
	qboolean         follow_held;
	qboolean         cursor_focus;
	qboolean         connected;
	int              stats_cols;
	char             held_stem[64];
	rt_weapon_pose_t pose;
	rt_weapon_pose_t default_pose;
	float            global_fovscale;
	float            global_wide;
	char             save_path[MAX_OSPATH];
	char             status_msg[160];
} wpncalib_snap_t;

typedef struct
{
	qboolean         set_pose;
	char             target_stem[64];
	int              target_mode;
	int              target_variant;
	rt_weapon_pose_t pose;
	qboolean         set_pos_mode;
	int              new_pos_mode;
	qboolean         set_enhanced_models;
	int              new_enhanced_models;
	qboolean         set_selected;
	int              new_selected_idx;
	qboolean         set_follow_held;
	qboolean         new_follow_held;
	qboolean         set_global_fovscale;
	float            new_global_fovscale;
	qboolean         set_global_wide;
	float            new_global_wide;
	qboolean         do_copy_other;
	qboolean         do_copy_variant;
	qboolean         do_reset_pose;
	qboolean         do_save;
	qboolean         do_reload;
	qboolean         do_close;
	int              switch_impulse;
} wpncalib_pending_t;

static cmd_function_t    *wpncalib_cmd;
static qboolean           wpncalib_open;
static qboolean           wpncalib_cursor_focus;
static qboolean           wpncalib_cursor_applied;
static wpncalib_snap_t    wpncalib_snap;
static wpncalib_pending_t wpncalib_pending;
static char               wpncalib_selected_stem[64];
static char               wpncalib_status[160];
static qboolean           wpncalib_follow_held = true;

static void RT_WpnCalib_SetStatus (const char *fmt, ...)
{
	va_list ap;

	va_start (ap, fmt);
	q_vsnprintf (wpncalib_status, sizeof (wpncalib_status), fmt, ap);
	va_end (ap);
}

static void RT_WpnCalib_ApplyCursorMode (qboolean focus)
{
	wpncalib_cursor_focus = focus;
	wpncalib_cursor_applied = focus;
	Key_ClearStates ();
	QR_GUI_ClearInputState ();

	if (focus)
	{
		IN_FreeCursorForGui ();
		SDL_ShowCursor (SDL_DISABLE);
		QR_GUI_SetMouseCursor (1);
	}
	else
	{
		SDL_ShowCursor (SDL_ENABLE);
		QR_GUI_SetMouseCursor (0);
		if (key_dest == key_game)
			IN_Activate ();
	}
}

static void RT_WpnCalib_SetOpen (qboolean open)
{
	if (open == wpncalib_open)
		return;

	wpncalib_open = open;
	wpncalib_pending = (wpncalib_pending_t){0};

	if (open)
	{
		wpncalib_follow_held = true;
		wpncalib_status[0] = '\0';
		if (key_dest == key_console && cls.state == ca_connected)
			Con_ToggleConsole_f ();
		RT_WpnCalib_ApplyCursorMode (true);
		return;
	}

	wpncalib_cursor_focus = false;
	wpncalib_cursor_applied = false;
	QR_GUI_ClearInputState ();
	Key_ClearStates ();
	SDL_ShowCursor (SDL_ENABLE);
	QR_GUI_SetMouseCursor (0);
	if (key_dest == key_game)
		IN_Activate ();
}

static void RT_WpnCalib_Cmd_f (void)
{
	if (Cmd_Argc () >= 2)
	{
		const int req = atoi (Cmd_Argv (1));
		if (req == 0)
		{
			RT_WpnCalib_SetOpen (false);
			return;
		}
	}
	else if (wpncalib_open)
	{
		RT_WpnCalib_SetOpen (false);
		return;
	}

	if (cls.state != ca_connected || !cl.worldmodel)
	{
		Con_Printf ("rt_wpn_calibrate: load a map first\n");
		return;
	}

	RT_WpnCalib_SetOpen (true);
}

void RT_WpnCalib_Register (void)
{
	if (wpncalib_cmd == NULL)
		wpncalib_cmd = Cmd_AddCommand2 ("rt_wpn_calibrate", RT_WpnCalib_Cmd_f, src_command);
}

void RT_WpnCalib_Unregister (void)
{
	RT_WpnCalib_Close ();
	if (wpncalib_cmd != NULL)
	{
		Cmd_RemoveCommand (wpncalib_cmd);
		wpncalib_cmd = NULL;
	}
}

qboolean RT_WpnCalib_Active (void)
{
	return wpncalib_open;
}

qboolean RT_WpnCalib_CursorActive (void)
{
	return wpncalib_open && wpncalib_cursor_focus;
}

void RT_WpnCalib_Close (void)
{
	RT_WpnCalib_SetOpen (false);
}

static int RT_WpnCalib_CompareStems (const void *a, const void *b)
{
	const char *sa = (const char *)a;
	const char *sb = (const char *)b;

	return q_strcasecmp (sa, sb);
}

static void RT_WpnCalib_AddStem (wpncalib_snap_t *snap, const char *name_or_path)
{
	char stem[64];

	if (!name_or_path || !name_or_path[0])
		return;

	RT_WeaponExtractStem (name_or_path, stem, sizeof (stem));
	if (!stem[0] || snap->stem_count >= WPNCALIB_MAX_STEMS)
		return;

	for (int i = 0; i < snap->stem_count; i++)
	{
		if (q_strcasecmp (snap->stems[i], stem) == 0)
			return;
	}

	q_strlcpy (snap->stems[snap->stem_count++], stem, sizeof (snap->stems[0]));
}

static void RT_WpnCalib_BuildStemList (wpncalib_snap_t *snap)
{
	const int entries = RT_WEAPONS_EntryCount ();

	snap->stem_count = 0;
	for (int i = 0; i < entries; i++)
		RT_WpnCalib_AddStem (snap, RT_WEAPONS_EntryName (i));

	if (snap->connected)
	{
		for (int i = 1; i < MAX_MODELS; i++)
		{
			qmodel_t *m = cl.model_precache[i];
			if (!m || m->type != mod_alias)
				continue;
			const char *base = COM_SkipPath (m->name);
			if (q_strncasecmp (base, "v_", 2) == 0)
				RT_WpnCalib_AddStem (snap, m->name);
		}
		if (cl.viewent.model && cl.viewent.model->name[0])
			RT_WpnCalib_AddStem (snap, cl.viewent.model->name);
	}

	if (snap->stem_count > 1)
		qsort (snap->stems, (size_t)snap->stem_count, sizeof (snap->stems[0]), RT_WpnCalib_CompareStems);

	for (int i = 0; i < snap->stem_count; i++)
		snap->stem_ptrs[i] = snap->stems[i];
}

static int RT_WpnCalib_FindStemIndex (const wpncalib_snap_t *snap, const char *stem)
{
	if (!stem || !stem[0])
		return -1;
	for (int i = 0; i < snap->stem_count; i++)
	{
		if (q_strcasecmp (snap->stems[i], stem) == 0)
			return i;
	}
	return -1;
}

static const qmodel_t *RT_WpnCalib_FindLoadedModel (const char *stem)
{
	char model_stem[64];

	if (!stem || !stem[0] || cls.state != ca_connected || !cl.worldmodel)
		return NULL;

	if (cl.viewent.model && cl.viewent.model->name[0])
	{
		RT_WeaponExtractStem (cl.viewent.model->name, model_stem, sizeof (model_stem));
		if (q_strcasecmp (model_stem, stem) == 0)
			return cl.viewent.model;
	}

	for (int i = 1; i < MAX_MODELS; i++)
	{
		const qmodel_t *m = cl.model_precache[i];
		if (!m || m->type != mod_alias)
			continue;
		RT_WeaponExtractStem (m->name, model_stem, sizeof (model_stem));
		if (q_strcasecmp (model_stem, stem) == 0)
			return m;
	}

	return NULL;
}

static int RT_WpnCalib_ResolveStemVariant (const char *stem, qboolean *out_model_loaded)
{
	const qmodel_t *m = RT_WpnCalib_FindLoadedModel (stem);
	if (m)
	{
		if (out_model_loaded)
			*out_model_loaded = true;
		return RT_WEAPONS_ModelVariant (m);
	}

	if (out_model_loaded)
		*out_model_loaded = false;
	return CVAR_TO_BOOL (r_enhancedmodels) ? RT_WEAPON_VARIANT_ENHANCED : RT_WEAPON_VARIANT_CLASSIC;
}

static int RT_WpnCalib_CountStatsCols (void)
{
	const unsigned panels = CVAR_TO_UINT32 (rt_stats_panels);
	int            cols = 0;

	if (panels & (1u << (RT_STATS_PROFILE - 1)))
		cols += 4;
	if (panels & (1u << (RT_STATS_PASSES - 1)))
		cols += 1;
	if (panels & (1u << (RT_STATS_RAYS - 1)))
		cols += 1;
	if (panels & (1u << (RT_STATS_WORLD - 1)))
		cols += 1;
	return cols;
}

static void RT_WpnCalib_RefreshSelectedPose (wpncalib_snap_t *s)
{
	int idx = RT_WpnCalib_FindStemIndex (s, wpncalib_selected_stem);
	if (idx < 0 && s->stem_count > 0)
	{
		idx = 0;
		q_strlcpy (wpncalib_selected_stem, s->stems[0], sizeof (wpncalib_selected_stem));
	}
	s->selected_idx = idx;

	if (idx < 0)
	{
		s->active_variant = s->enhanced_models ? RT_WEAPON_VARIANT_ENHANCED : RT_WEAPON_VARIANT_CLASSIC;
		s->model_loaded = false;
		s->has_explicit_pose = false;
		s->pose = RT_WeaponPoseDefault (s->pos_mode);
		s->default_pose = s->pose;
		return;
	}

	s->active_variant = RT_WpnCalib_ResolveStemVariant (s->stems[idx], &s->model_loaded);
	s->pose = RT_WEAPONS_GetPose (s->stems[idx], s->pos_mode, s->active_variant);
	s->has_explicit_pose = RT_WEAPONS_HasExplicitPose (s->stems[idx], s->pos_mode, s->active_variant);
	s->default_pose = RT_WeaponPoseDefault (s->pos_mode);
}

static void RT_WpnCalib_RefreshSnapshot (void)
{
	wpncalib_snap_t *s = &wpncalib_snap;

	s->connected = (cls.state == ca_connected && cl.worldmodel != NULL) ? true : false;
	s->pos_mode = RT_WeaponNormalizeMode (CVAR_TO_INT32 (rt_viewm_pos));
	s->enhanced_models = CVAR_TO_BOOL (r_enhancedmodels) ? 1 : 0;
	s->follow_held = wpncalib_follow_held;
	s->cursor_focus = wpncalib_cursor_focus;
	s->global_fovscale = CVAR_TO_FLOAT (rt_viewm_fovscale);
	s->global_wide = CVAR_TO_FLOAT (rt_viewm_wide);

	const char *gname = com_gamedir[0] ? COM_SkipPath (com_gamedir) : "";
	if (gname[0])
		q_snprintf (s->save_path, sizeof (s->save_path), "File: %s/qray.weapons.yaml", gname);
	else
		q_strlcpy (s->save_path, "File: qray.weapons.yaml", sizeof (s->save_path));

	s->stats_cols = RT_WpnCalib_CountStatsCols ();

	s->held_stem[0] = '\0';
	if (s->connected && cl.viewent.model && cl.viewent.model->name[0])
		RT_WeaponExtractStem (cl.viewent.model->name, s->held_stem, sizeof (s->held_stem));

	RT_WpnCalib_BuildStemList (s);
	if (wpncalib_follow_held && s->held_stem[0])
		q_strlcpy (wpncalib_selected_stem, s->held_stem, sizeof (wpncalib_selected_stem));

	RT_WpnCalib_RefreshSelectedPose (s);
	q_strlcpy (s->status_msg, wpncalib_status, sizeof (s->status_msg));
}

static void RT_WpnCalib_DrainUiToggles (const wpncalib_pending_t *p)
{
	if (p->set_follow_held)
		wpncalib_follow_held = p->new_follow_held;

	if (p->set_selected && p->new_selected_idx >= 0 && p->new_selected_idx < wpncalib_snap.stem_count)
		q_strlcpy (wpncalib_selected_stem, wpncalib_snap.stems[p->new_selected_idx], sizeof (wpncalib_selected_stem));

	if (p->set_pos_mode)
		Cvar_SetValueQuick (&rt_viewm_pos, p->new_pos_mode == 1 ? 1.0f : 0.0f);

	if (p->set_enhanced_models)
	{
		GL_SynchronizeEndRenderingTask ();
		Cvar_SetValueQuick (&r_enhancedmodels, p->new_enhanced_models ? 1.0f : 0.0f);
		RT_WpnCalib_SetStatus ("Models: %s", p->new_enhanced_models ? "Enhanced" : "Classic");
	}
}

static void RT_WpnCalib_DrainPoseEdits (const wpncalib_pending_t *p)
{
	if (p->set_pose && p->target_stem[0])
		RT_WEAPONS_SetPose (p->target_stem, p->target_mode, p->target_variant, &p->pose);

	if (p->set_global_fovscale)
		Cvar_SetValueQuick (&rt_viewm_fovscale, p->new_global_fovscale);

	if (p->set_global_wide)
		Cvar_SetValueQuick (&rt_viewm_wide, p->new_global_wide);
}

static void RT_WpnCalib_DrainPoseActions (const wpncalib_pending_t *p)
{
	if (!wpncalib_selected_stem[0])
		return;

	const int cur_mode = RT_WeaponNormalizeMode (CVAR_TO_INT32 (rt_viewm_pos));
	const int cur_variant = RT_WpnCalib_ResolveStemVariant (wpncalib_selected_stem, NULL);

	if (p->do_copy_other)
	{
		const int src_mode = (cur_mode == 1) ? 0 : 1;
		RT_WEAPONS_CopyPose (wpncalib_selected_stem, cur_mode, cur_variant, src_mode, cur_variant);
		RT_WpnCalib_SetStatus ("Copied %s -> %s (%s) for %s", RT_WeaponModeName (src_mode),
		                       RT_WeaponModeName (cur_mode), RT_WeaponVariantName (cur_variant),
		                       wpncalib_selected_stem);
	}
	if (p->do_copy_variant)
	{
		const int src_var = (cur_variant == RT_WEAPON_VARIANT_ENHANCED)
		                        ? RT_WEAPON_VARIANT_CLASSIC
		                        : RT_WEAPON_VARIANT_ENHANCED;
		RT_WEAPONS_CopyPose (wpncalib_selected_stem, cur_mode, cur_variant, cur_mode, src_var);
		RT_WpnCalib_SetStatus ("Copied %s -> %s (%s) for %s", RT_WeaponVariantName (src_var),
		                       RT_WeaponVariantName (cur_variant), RT_WeaponModeName (cur_mode),
		                       wpncalib_selected_stem);
	}
	if (p->do_reset_pose)
	{
		RT_WEAPONS_ResetPose (wpncalib_selected_stem, cur_mode, cur_variant);
		RT_WpnCalib_SetStatus ("Reset %s (%s, %s)", wpncalib_selected_stem,
		                       RT_WeaponModeName (cur_mode), RT_WeaponVariantName (cur_variant));
	}
}

static void RT_WpnCalib_DrainFileAndImpulse (const wpncalib_pending_t *p)
{
	if (p->do_reload)
	{
		RT_WEAPONS_Reload ();
		RT_WpnCalib_SetStatus ("Reloaded qray.weapons.yaml");
	}
	if (p->do_save)
	{
		if (RT_WEAPONS_SaveFile (NULL, 0))
		{
			const char *gname = com_gamedir[0] ? COM_SkipPath (com_gamedir) : "";
			RT_WpnCalib_SetStatus ("Saved: %s/qray.weapons.yaml", gname[0] ? gname : "id1");
		}
		else
			RT_WpnCalib_SetStatus ("Save failed (check gamedir)");
	}
	if (p->switch_impulse > 0 && cls.state == ca_connected)
		Cbuf_AddText (va ("impulse %d\n", p->switch_impulse));
}

static void RT_WpnCalib_SyncCursorMode (void)
{
	const qboolean want_cursor = (wpncalib_cursor_focus && key_dest == key_game) ? true : false;

	if (want_cursor && (!wpncalib_cursor_applied || SDL_GetRelativeMouseMode () == SDL_TRUE))
	{
		RT_WpnCalib_ApplyCursorMode (true);
	}
	else if (!want_cursor && wpncalib_cursor_applied)
	{
		wpncalib_cursor_applied = false;
		QR_GUI_ClearInputState ();
		QR_GUI_SetMouseCursor (0);
		SDL_ShowCursor (SDL_ENABLE);
	}
}

void RT_WpnCalib_DrainActions (void)
{
	wpncalib_pending_t p;

	if (Tasks_IsWorker ())
		return;

	p = wpncalib_pending;
	wpncalib_pending = (wpncalib_pending_t){0};

	if (p.do_close || (wpncalib_open && (cls.state != ca_connected || !cl.worldmodel)))
	{
		RT_WpnCalib_SetOpen (false);
		return;
	}
	if (!wpncalib_open)
		return;

	RT_WpnCalib_DrainUiToggles (&p);
	RT_WpnCalib_DrainPoseEdits (&p);
	RT_WpnCalib_DrainPoseActions (&p);
	RT_WpnCalib_DrainFileAndImpulse (&p);
	RT_WpnCalib_SyncCursorMode ();
	RT_WpnCalib_RefreshSnapshot ();
}

typedef struct
{
	const char *label;
	float       min_v;
	float       max_v;
	float       reset_val;
	const char *fmt;
	const char *tip;
} wpncalib_float_desc_t;

static qboolean RT_WpnCalib_FloatRow (const wpncalib_float_desc_t *d, float *val, qboolean allow_reset)
{
	qboolean changed = false;

	if (QR_GUI_SliderFloatFmt (d->label, val, d->min_v, d->max_v, d->fmt, d->tip))
		changed = true;
	if (QR_GUI_ResetButton (d->label, allow_reset ? 1 : 0))
	{
		*val = d->reset_val;
		changed = true;
	}
	return changed;
}

static void RT_WpnCalib_DrawWeaponSwitcher (const wpncalib_snap_t *s)
{
	static const int slots[8] = {1, 2, 3, 4, 5, 6, 7, 8};

	QR_GUI_PushDisabled (!s->connected ? 1 : 0);
	for (int i = 0; i < 8; i++)
	{
		char btn[8];
		q_snprintf (btn, sizeof (btn), "%d", slots[i]);
		if (i > 0)
			QR_GUI_SameLine ();
		if (QR_GUI_Button (btn))
		{
			wpncalib_pending.switch_impulse = slots[i];
			wpncalib_pending.set_follow_held = true;
			wpncalib_pending.new_follow_held = true;
		}
		QR_GUI_Tooltip ("Switch weapon slot");
	}
	QR_GUI_SameLine ();
	if (QR_GUI_Button ("Next"))
	{
		wpncalib_pending.switch_impulse = 10;
		wpncalib_pending.set_follow_held = true;
		wpncalib_pending.new_follow_held = true;
	}
	QR_GUI_Tooltip ("Cycle next weapon (impulse 10, works with mod weapons)");
	QR_GUI_SameLine ();
	if (QR_GUI_Button ("All"))
		wpncalib_pending.switch_impulse = 9;
	QR_GUI_Tooltip ("Give all weapons & ammo (impulse 9 cheat)");
	QR_GUI_PopDisabled ();
}

static void RT_WpnCalib_DrawModeCombos (const wpncalib_snap_t *s)
{
	static const char *const pos_items[2] = {"Classic", "Modern"};
	static const char *const mdl_items[2] = {"Classic", "Enhanced"};
	int                      mode = s->pos_mode;
	int                      mdl = s->enhanced_models ? 1 : 0;
	int                      sel = s->selected_idx;
	int                      follow = s->follow_held ? 1 : 0;

	if (QR_GUI_Combo ("Position", &mode, pos_items, 2, "Edit classic (centered) or modern (right-side) weapon pose"))
	{
		wpncalib_pending.set_pos_mode = true;
		wpncalib_pending.new_pos_mode = mode;
	}
	if (QR_GUI_Combo ("Models", &mdl, mdl_items, 2, "Switch classic (.mdl) or enhanced (.md5mesh) models"))
	{
		wpncalib_pending.set_enhanced_models = true;
		wpncalib_pending.new_enhanced_models = mdl;
	}
	if (QR_GUI_Checkbox ("Follow held weapon", &follow, "Automatically select the currently held viewmodel"))
	{
		wpncalib_pending.set_follow_held = true;
		wpncalib_pending.new_follow_held = follow ? true : false;
	}
	if (QR_GUI_ComboFiltered ("Weapon", &sel, s->stem_ptrs, s->stem_count, "Weapon entry or model stem to edit"))
	{
		wpncalib_pending.set_selected = true;
		wpncalib_pending.new_selected_idx = sel;
		wpncalib_pending.set_follow_held = true;
		wpncalib_pending.new_follow_held = false;
	}
}

static void RT_WpnCalib_DrawHeaderStatus (const wpncalib_snap_t *s)
{
	const int   sel = s->selected_idx;
	const char *cur_name = (sel >= 0 && sel < s->stem_count) ? s->stems[sel] : "(none)";
	const char *var_note = "";

	if (s->enhanced_models && s->active_variant == RT_WEAPON_VARIANT_CLASSIC && s->model_loaded)
		var_note = ", mdl only";
	else if (s->active_variant == RT_WEAPON_VARIANT_ENHANCED && !s->has_explicit_pose)
		var_note = ", inherited";

	QR_GUI_LabelDim (va ("Held: %s | Editing: %s (pos: %s, mdl: %s%s)",
	                     s->held_stem[0] ? s->held_stem : "-",
	                     cur_name,
	                     RT_WeaponModeName (s->pos_mode),
	                     RT_WeaponVariantName (s->active_variant),
	                     var_note));
}

static void RT_WpnCalib_DrawHeaderActions (const wpncalib_snap_t *s)
{
	if (QR_GUI_Button ("Save YAML"))
		wpncalib_pending.do_save = true;
	QR_GUI_SameLine ();
	if (QR_GUI_Button (s->pos_mode == 1 ? "Copy Classic Pos" : "Copy Modern Pos"))
		wpncalib_pending.do_copy_other = true;
	QR_GUI_SameLine ();
	if (QR_GUI_Button (s->active_variant == RT_WEAPON_VARIANT_ENHANCED ? "Copy Classic Mdl" : "Copy Enhanced Mdl"))
		wpncalib_pending.do_copy_variant = true;
	QR_GUI_Tooltip ("Copy this weapon's pose from the other model variant");

	if (QR_GUI_Button ("Reset Pose"))
		wpncalib_pending.do_reset_pose = true;
	QR_GUI_SameLine ();
	if (QR_GUI_Button ("Reload"))
		wpncalib_pending.do_reload = true;
	QR_GUI_SameLine ();
	if (QR_GUI_Button ("Close"))
		wpncalib_pending.do_close = true;
}

static void RT_WpnCalib_DrawHeader (const wpncalib_snap_t *s)
{
	QR_GUI_SectionTitle ("Weapon Calibrator (devmode)");
	QR_GUI_LabelDim (s->cursor_focus
	                 ? "Tab: live play/shoot | Ctrl+click slider: type | Esc: close"
	                 : "PLAY MODE (shooting/moving) — press Tab to edit sliders");

	RT_WpnCalib_DrawModeCombos (s);
	RT_WpnCalib_DrawWeaponSwitcher (s);
	RT_WpnCalib_DrawHeaderStatus (s);
	RT_WpnCalib_DrawHeaderActions (s);

	QR_GUI_LabelDim (s->status_msg[0] ? s->status_msg : s->save_path);
	QR_GUI_Separator ();
}

static qboolean RT_WpnCalib_DrawPoseSection (rt_weapon_pose_t *pose, const rt_weapon_pose_t *def)
{
	const wpncalib_float_desc_t kScale  = {"Scale", RT_WEAPON_SCALE_MIN, RT_WEAPON_SCALE_MAX, def->scale, "%.3f", "Uniform 3D weapon scale"};
	const wpncalib_float_desc_t kFwd    = {"Offset Forward", -20.0f, 20.0f, def->offset[0], "%.2f", "Forward/back shift in unscaled Quake units"};
	const wpncalib_float_desc_t kRight  = {"Offset Right", -20.0f, 20.0f, def->offset[1], "%.2f", "Left/right shift (+ moves weapon right)"};
	const wpncalib_float_desc_t kUp     = {"Offset Up", -20.0f, 20.0f, def->offset[2], "%.2f", "Up/down shift (+ moves weapon up)"};
	const wpncalib_float_desc_t kPitch  = {"Angle Pitch", -RT_WEAPON_ANGLE_MAX, RT_WEAPON_ANGLE_MAX, def->angles[0], "%.2f", "Pitch degrees (+ tilts barrel up)"};
	const wpncalib_float_desc_t kYaw    = {"Angle Yaw", -RT_WEAPON_ANGLE_MAX, RT_WEAPON_ANGLE_MAX, def->angles[1], "%.2f", "Yaw degrees (+ turns barrel right)"};
	const wpncalib_float_desc_t kRoll   = {"Angle Roll", -RT_WEAPON_ANGLE_MAX, RT_WEAPON_ANGLE_MAX, def->angles[2], "%.2f", "Roll degrees"};
	qboolean                    edited = false;

	QR_GUI_SectionHeader ("Pose (per weapon)");
	edited |= RT_WpnCalib_FloatRow (&kScale, &pose->scale, fabsf (pose->scale - def->scale) > 1e-4f);
	edited |= RT_WpnCalib_FloatRow (&kFwd, &pose->offset[0], fabsf (pose->offset[0] - def->offset[0]) > 1e-4f);
	edited |= RT_WpnCalib_FloatRow (&kRight, &pose->offset[1], fabsf (pose->offset[1] - def->offset[1]) > 1e-4f);
	edited |= RT_WpnCalib_FloatRow (&kUp, &pose->offset[2], fabsf (pose->offset[2] - def->offset[2]) > 1e-4f);
	edited |= RT_WpnCalib_FloatRow (&kPitch, &pose->angles[0], fabsf (pose->angles[0] - def->angles[0]) > 1e-4f);
	edited |= RT_WpnCalib_FloatRow (&kYaw, &pose->angles[1], fabsf (pose->angles[1] - def->angles[1]) > 1e-4f);
	edited |= RT_WpnCalib_FloatRow (&kRoll, &pose->angles[2], fabsf (pose->angles[2] - def->angles[2]) > 1e-4f);
	return edited;
}

static qboolean RT_WpnCalib_DrawFovAndMuzzle (rt_weapon_pose_t *pose, const wpncalib_snap_t *s)
{
	qboolean edited = false;

	QR_GUI_SectionHeader ("FOV / Wide (per weapon)");
	{
		const qboolean              has_fov = pose->fov_scale > 0.0f;
		float                       shown = CLAMP (RT_WEAPON_FOVSCALE_MIN, has_fov ? pose->fov_scale : s->global_fovscale, RT_WEAPON_FOVSCALE_MAX);
		const wpncalib_float_desc_t d = {
			"FOV Scale", RT_WEAPON_FOVSCALE_MIN, RT_WEAPON_FOVSCALE_MAX, 0.0f,
			has_fov ? "%.3f" : "%.3f (global)", "Per-weapon FOV scale override (Reset inherits global)",
		};
		if (RT_WpnCalib_FloatRow (&d, &shown, has_fov))
		{
			pose->fov_scale = (shown <= 0.0f) ? 0.0f : shown;
			edited = true;
		}
	}
	{
		const qboolean              has_wide = pose->wide > 0.0f;
		float                       shown = CLAMP (RT_WEAPON_WIDE_MIN, has_wide ? pose->wide : s->global_wide, RT_WEAPON_WIDE_MAX);
		const wpncalib_float_desc_t d = {
			"Wide", RT_WEAPON_WIDE_MIN, RT_WEAPON_WIDE_MAX, 0.0f,
			has_wide ? "%.3f" : "%.3f (global)", "Per-weapon horizontal stretch override (Reset inherits global)",
		};
		if (RT_WpnCalib_FloatRow (&d, &shown, has_wide))
		{
			pose->wide = (shown <= 0.0f) ? 0.0f : shown;
			edited = true;
		}
	}

	QR_GUI_SectionHeader ("Muzzle Offset (per weapon)");
	{
		const wpncalib_float_desc_t kMx = {"Muzzle Forward", -20.0f, 20.0f, 0.0f, "%.2f", "Visual projectile/beam forward tweak (modern mode)"};
		const wpncalib_float_desc_t kMy = {"Muzzle Right", -20.0f, 20.0f, 0.0f, "%.2f", "Visual projectile/beam right tweak (modern mode)"};
		const wpncalib_float_desc_t kMz = {"Muzzle Up", -20.0f, 20.0f, 0.0f, "%.2f", "Visual projectile/beam up tweak (modern mode)"};

		edited |= RT_WpnCalib_FloatRow (&kMx, &pose->muzzle_offset[0], fabsf (pose->muzzle_offset[0]) > 1e-4f);
		edited |= RT_WpnCalib_FloatRow (&kMy, &pose->muzzle_offset[1], fabsf (pose->muzzle_offset[1]) > 1e-4f);
		edited |= RT_WpnCalib_FloatRow (&kMz, &pose->muzzle_offset[2], fabsf (pose->muzzle_offset[2]) > 1e-4f);
	}

	return edited;
}

static void RT_WpnCalib_DrawGlobalsSection (const wpncalib_snap_t *s)
{
	if (!QR_GUI_Section ("Global Defaults (cvars)", 1))
		return;

	float                       gfov = CLAMP (RT_WEAPON_FOVSCALE_MIN, s->global_fovscale, RT_WEAPON_FOVSCALE_MAX);
	const wpncalib_float_desc_t dfov = {
		"viewmodel_fov_scale", RT_WEAPON_FOVSCALE_MIN, RT_WEAPON_FOVSCALE_MAX, WPNCALIB_DEFAULT_FOV,
		"%.3f", "Global rt_viewm_fovscale cvar (used when weapon FOV Scale is global)",
	};
	if (RT_WpnCalib_FloatRow (&dfov, &gfov, fabsf (gfov - WPNCALIB_DEFAULT_FOV) > 1e-4f))
	{
		wpncalib_pending.set_global_fovscale = true;
		wpncalib_pending.new_global_fovscale = gfov;
	}

	float                       gwide = CLAMP (RT_WEAPON_WIDE_MIN, s->global_wide, RT_WEAPON_WIDE_MAX);
	const wpncalib_float_desc_t dwide = {
		"viewmodel_wide", RT_WEAPON_WIDE_MIN, RT_WEAPON_WIDE_MAX, WPNCALIB_DEFAULT_WID,
		"%.3f", "Global rt_viewm_wide cvar (used when weapon Wide is global)",
	};
	if (RT_WpnCalib_FloatRow (&dwide, &gwide, fabsf (gwide - WPNCALIB_DEFAULT_WID) > 1e-4f))
	{
		wpncalib_pending.set_global_wide = true;
		wpncalib_pending.new_global_wide = gwide;
	}
}

static void RT_WpnCalib_ComputePanelRect (int viewport_w, int viewport_h, int stats_cols,
                                          int *out_x, int *out_w, int *out_h)
{
	int panel_w = CLAMP (320, viewport_w - 24, 500);
	int panel_h = CLAMP (280, viewport_h - 24, 1040);
	int panel_x = 12;

	if (stats_cols == 1 && viewport_w >= 340 + panel_w + 12)
		panel_x = 340;
	else if (stats_cols > 1 && viewport_w >= panel_w + 24)
		panel_x = viewport_w - panel_w - 12;
	if (panel_x < 12)
		panel_x = 12;

	*out_x = panel_x;
	*out_w = panel_w;
	*out_h = panel_h;
}

void RT_WpnCalib_DrawGui (int viewport_w, int viewport_h)
{
	const wpncalib_snap_t *s = &wpncalib_snap;

	if (!wpncalib_open || !QR_GUI_Ready ())
		return;

	int panel_x = 12, panel_w = 500, panel_h = 600;
	RT_WpnCalib_ComputePanelRect (viewport_w, viewport_h, s->stats_cols, &panel_x, &panel_w, &panel_h);

	QR_GUI_BeginPanel ("##rt_wpn_calib", panel_x, 12, panel_w, panel_h);
	RT_WpnCalib_DrawHeader (s);

	QR_GUI_BeginScroll ();

	rt_weapon_pose_t pose = s->pose;
	qboolean         edited = false;
	const qboolean   has_stem = (s->selected_idx >= 0 && s->selected_idx < s->stem_count) ? true : false;

	QR_GUI_PushDisabled (!has_stem ? 1 : 0);
	edited |= RT_WpnCalib_DrawPoseSection (&pose, &s->default_pose);
	edited |= RT_WpnCalib_DrawFovAndMuzzle (&pose, s);
	QR_GUI_PopDisabled ();

	if (edited && has_stem)
	{
		wpncalib_pending.set_pose = true;
		q_strlcpy (wpncalib_pending.target_stem, s->stems[s->selected_idx], sizeof (wpncalib_pending.target_stem));
		wpncalib_pending.target_mode = s->pos_mode;
		wpncalib_pending.target_variant = s->active_variant;
		wpncalib_pending.pose = pose;
	}

	RT_WpnCalib_DrawGlobalsSection (s);

	QR_GUI_EndScroll ();
	QR_GUI_EndPanel ();
}

static qboolean RT_WpnCalib_HandleShortcutKey (const SDL_Event *e, qboolean *out_handled)
{
	if (!wpncalib_cursor_focus)
	{
		if (e->type == SDL_KEYDOWN && !e->key.repeat && e->key.keysym.scancode == SDL_SCANCODE_TAB)
		{
			RT_WpnCalib_ApplyCursorMode (true);
			*out_handled = true;
		}
		else
			*out_handled = false;
		return true;
	}

	if (QR_GUI_WantsKeyboard ())
		return false;

	if ((e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) && e->key.keysym.scancode == SDL_SCANCODE_GRAVE)
	{
		*out_handled = false;
		return true;
	}
	if (e->type == SDL_KEYDOWN && !e->key.repeat && e->key.keysym.scancode == SDL_SCANCODE_TAB)
	{
		RT_WpnCalib_ApplyCursorMode (false);
		*out_handled = true;
		return true;
	}
	if (e->type == SDL_KEYDOWN && !e->key.repeat && e->key.keysym.sym == SDLK_ESCAPE)
	{
		RT_WpnCalib_SetOpen (false);
		*out_handled = true;
		return true;
	}
	return false;
}

static qboolean RT_WpnCalib_IsGuiInputEvent (Uint32 type)
{
	switch (type)
	{
	case SDL_KEYDOWN:
	case SDL_KEYUP:
	case SDL_TEXTINPUT:
	case SDL_TEXTEDITING:
	case SDL_MOUSEMOTION:
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
	case SDL_MOUSEWHEEL:
		return true;
	default:
		return false;
	}
}

qboolean RT_WpnCalib_GuiProcessEvent (const void *sdl_event)
{
	const SDL_Event *e = (const SDL_Event *)sdl_event;

	if (!wpncalib_open || !QR_GUI_Ready ())
		return false;

	if (e->type == SDL_WINDOWEVENT)
	{
		QR_GUI_ProcessEvent (e);
		return false;
	}

	if (key_dest == key_console || key_dest == key_message || key_dest == key_menu)
		return false;

	qboolean handled = false;
	if (RT_WpnCalib_HandleShortcutKey (e, &handled))
		return handled;

	if (RT_WpnCalib_IsGuiInputEvent (e->type))
	{
		QR_GUI_ProcessEvent (e);
		return true;
	}
	return false;
}
