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
#include "glquake.h"
#include "qr_gui.h"

extern qboolean keydown[MAX_KEYS];

const char *RT_StatsTabName (int tab)
{
	return qrProfilerTabLabel ((QrProfilerTab)CLAMP (0, tab, QR_PROFILER_TAB_COUNT - 1));
}

qboolean RT_Stats_KeyEvent (int key)
{
	if (!RT_StatsEnabled ())
		return false;

	if (!keydown[K_CTRL] || !keydown[K_SHIFT] || keydown[K_ALT])
		return false;

	if (key == K_LEFTARROW || key == K_KP_LEFTARROW)
	{
		Cvar_SetValueQuick (&rt_stats_tab,
		                    (float)((RT_StatsActiveTab () + RT_STATS_TAB_COUNT - 1) % RT_STATS_TAB_COUNT));
		return true;
	}

	if (key == K_RIGHTARROW || key == K_KP_RIGHTARROW)
	{
		Cvar_SetValueQuick (&rt_stats_tab, (float)((RT_StatsActiveTab () + 1) % RT_STATS_TAB_COUNT));
		return true;
	}

	if (key >= '1' && key < '1' + RT_STATS_TAB_COUNT)
	{
		Cvar_SetValueQuick (&rt_stats_tab, (float)(key - '1'));
		return true;
	}

	return false;
}

void RT_StatsGuiReset (void)
{
	qrProfilerOverlayReset ();
}

void RT_StatsDrawGui (void)
{
	const qboolean enabled = RT_StatsEnabled ();
	const qboolean recording = RT_StatsRecording ();
	double         interval;

	if (!QR_GUI_Ready ())
		return;

	RT_Prof_EnsureScopes ();
	RT_Prof_SyncHostOverlayData ();

	interval = CLAMP (QR_PROFILER_MIN_WINDOW_SEC, CVAR_TO_FLOAT (rt_stats_interval), QR_PROFILER_MAX_WINDOW_SEC);
	if (!(interval >= QR_PROFILER_MIN_WINDOW_SEC && interval <= QR_PROFILER_MAX_WINDOW_SEC))
		interval = QR_PROFILER_DEFAULT_WINDOW_SEC;

	const QrBool32 sampled =
		qrProfilerOverlayUpdate (vulkan_globals.instance, (enabled || recording) ? QR_TRUE : QR_FALSE, (float)interval);

	if (sampled && recording)
	{
		rt_stats_snapshot_t snap;

		RT_StatsCapture (&snap);
		RT_StatsRecordSample (&snap);
	}

	if (!enabled)
		return;

	QrProfilerOverlayDrawInfo info;
	memset (&info, 0, sizeof (info));
	info.tab = (QrProfilerTab)RT_StatsActiveTab ();
	info.x = 8.0f;
	info.y = 8.0f;
	info.alpha = 0.68f;
	info.hint = "Ctrl+Shift+Left/Right or 1..6: switch tab   rt_stats 0: hide";
	QR_GUI_GetOverlayFonts (&info.fonts);
	qrProfilerOverlayDraw (&info);
}
