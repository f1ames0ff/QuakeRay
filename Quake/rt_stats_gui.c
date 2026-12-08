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

#define RT_STATS_HISTORY 60

#define RT_STATS_COLOR_TOTAL   0xFFFF4D0Du
#define RT_STATS_COLOR_NEUTRAL 0xFFD3D3D3u
#define RT_STATS_COLOR_WHITE   0xFFFFFFFFu

#define RT_STATS_FRAME_WARN_MS  12.5f
#define RT_STATS_FRAME_CRIT_MS  16.67f
#define RT_STATS_BUDGET_WARN_MS 2.5f
#define RT_STATS_BUDGET_CRIT_MS 5.0f

enum
{
	RT_ID8_DIRECT_RESTIR = 0,
	RT_ID8_GRID_BUILD,
	RT_ID8_LV_TRACE,
	RT_ID8_LV_SHADE,
	RT_ID8_LV_INTEG,
	RT_ID8_FROXELS,
	RT_ID8_FG_TRACE,
	RT_ID8_FG_DENOISE,
	RT_ID8_FG_UPSCALE,
	RT_ID8_IND_SPEC,
	RT_ID8_SSDO,
	RT_ID8_GI_COMPOSE,
	RT_ID8_COUNT
};

enum
{
	RT_CP_TEMPORAL = 0,
	RT_CP_ATROUS,
	RT_CP_OVERLAY,
	RT_CP_OPTICAL,
	RT_CP_FLARE,
	RT_CP_POST_FINISH,
	RT_CP_POST_COPY,
	RT_CP_COUNT
};

typedef struct
{
	float samples[RT_STATS_HISTORY];
	int   count;
} rt_stats_series_t;

static const char *const rt_stats_tab_labels[RT_STATS_TAB_COUNT] = {
	"[1] Summary",
	"[2] CPU Tasks",
	"[3] CPU RHI",
	"[4] GPU Light",
	"[5] GPU Post",
	"[6] Rays/World",
};

static rt_stats_series_t rt_stats_series_gpu_frame;
static rt_stats_series_t rt_stats_series_gpu_pass[QR_GPU_PASS_COUNT];
static rt_stats_series_t rt_stats_series_id8[RT_ID8_COUNT];
static rt_stats_series_t rt_stats_series_cp[RT_CP_COUNT];
static rt_stats_series_t rt_stats_series_cpu_frame;
static rt_stats_series_t rt_stats_series_cpu_main;
static rt_stats_series_t rt_stats_series_cpu_wait;
static rt_stats_series_t rt_stats_series_cpu_draw;
static rt_stats_series_t rt_stats_series_cpu_draw_average;
static rt_stats_series_t rt_stats_series_renderer_cpu[QR_CPU_PASS_COUNT];
static rt_stats_series_t rt_stats_series_cpu_slot[RT_PROF_COUNT];
static rt_stats_series_t rt_stats_series_host[RT_HOST_SPEED_COUNT];
static rt_stats_series_t rt_stats_series_world;
static rt_stats_series_t rt_stats_series_dyn_blas_ms;

static rt_stats_snapshot_t rt_stats_overlay_snap;
static qboolean             rt_stats_overlay_sampled;
static double               rt_stats_overlay_next;
static unsigned             rt_stats_overlay_enabled;

const char *RT_StatsTabName (int tab)
{
	return rt_stats_tab_labels[CLAMP (0, tab, RT_STATS_TAB_COUNT - 1)];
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

static void RT_StatsSeriesReset (rt_stats_series_t *series)
{
	series->count = 0;
}

static void RT_StatsSeriesResetAll (void)
{
	int i;

	RT_StatsSeriesReset (&rt_stats_series_gpu_frame);
	for (i = 0; i < QR_GPU_PASS_COUNT; i++)
		RT_StatsSeriesReset (&rt_stats_series_gpu_pass[i]);
	for (i = 0; i < RT_ID8_COUNT; i++)
		RT_StatsSeriesReset (&rt_stats_series_id8[i]);
	for (i = 0; i < RT_CP_COUNT; i++)
		RT_StatsSeriesReset (&rt_stats_series_cp[i]);

	RT_StatsSeriesReset (&rt_stats_series_cpu_frame);
	RT_StatsSeriesReset (&rt_stats_series_cpu_main);
	RT_StatsSeriesReset (&rt_stats_series_cpu_wait);
	RT_StatsSeriesReset (&rt_stats_series_cpu_draw);
	RT_StatsSeriesReset (&rt_stats_series_cpu_draw_average);
	for (i = 0; i < QR_CPU_PASS_COUNT; i++)
		RT_StatsSeriesReset (&rt_stats_series_renderer_cpu[i]);
	for (i = 0; i < RT_PROF_COUNT; i++)
		RT_StatsSeriesReset (&rt_stats_series_cpu_slot[i]);

	for (i = 0; i < RT_HOST_SPEED_COUNT; i++)
		RT_StatsSeriesReset (&rt_stats_series_host[i]);

	RT_StatsSeriesReset (&rt_stats_series_world);
	RT_StatsSeriesReset (&rt_stats_series_dyn_blas_ms);
}

static void RT_StatsSeriesPush (rt_stats_series_t *series, float value)
{
	if (series->count < RT_STATS_HISTORY)
	{
		series->samples[series->count++] = value;
		return;
	}

	memmove (series->samples, series->samples + 1, sizeof (series->samples[0]) * (RT_STATS_HISTORY - 1));
	series->samples[RT_STATS_HISTORY - 1] = value;
}

static void RT_StatsOverlaySample (void)
{
	const rt_stats_snapshot_t *snap;
	int                        i;

	RT_StatsCapture (&rt_stats_overlay_snap);
	rt_stats_overlay_sampled = true;
	snap = &rt_stats_overlay_snap;

	if (snap->haveGpu)
	{
		RT_StatsSeriesPush (&rt_stats_series_dyn_blas_ms, snap->gpu.dynamicBlasCreateMs);
		if (snap->gpu.gpuTimingValid)
		{
			RT_StatsSeriesPush (&rt_stats_series_gpu_frame, snap->gpu.gpuFrameMs);
			for (i = 0; i < QR_GPU_PASS_COUNT; i++)
				RT_StatsSeriesPush (&rt_stats_series_gpu_pass[i], snap->gpu.gpuPassMs[i]);
		}
	}

	if (snap->haveIdTech8Timings && snap->idTech8Timings.valid)
	{
		const QrIdTech8GpuTimings *t = &snap->idTech8Timings;

		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_DIRECT_RESTIR], t->directRestirMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_GRID_BUILD], t->lightGridMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_LV_TRACE], t->lightVolumeTraceMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_LV_SHADE], t->lightVolumeShadeMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_LV_INTEG], t->lightVolumeIntegrateMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_FROXELS], t->froxelsMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_FG_TRACE], t->finalGatherMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_FG_DENOISE], t->giDenoiseMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_FG_UPSCALE], t->giUpscaleMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_IND_SPEC], t->indSpecHiZMs + t->indSpecTraceMs + t->indSpecUpscaleMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_SSDO], t->ssdoTraceMs + t->ssdoDenoiseMs);
		RT_StatsSeriesPush (&rt_stats_series_id8[RT_ID8_GI_COMPOSE], t->streamlinedComposeMs);
	}

	if (snap->haveComposePostTimings && snap->composePostTimings.valid)
	{
		const QrComposePostGpuTimings *cp = &snap->composePostTimings;

		RT_StatsSeriesPush (&rt_stats_series_cp[RT_CP_TEMPORAL], cp->composeTemporalMs);
		RT_StatsSeriesPush (&rt_stats_series_cp[RT_CP_ATROUS], cp->composeAtrousMs);
		RT_StatsSeriesPush (&rt_stats_series_cp[RT_CP_OVERLAY], cp->composeOverlayMs);
		RT_StatsSeriesPush (&rt_stats_series_cp[RT_CP_OPTICAL], cp->composeOpticalMs);
		RT_StatsSeriesPush (&rt_stats_series_cp[RT_CP_FLARE], cp->composeFlareMs);
		RT_StatsSeriesPush (&rt_stats_series_cp[RT_CP_POST_FINISH], cp->postFinishMs);
		RT_StatsSeriesPush (&rt_stats_series_cp[RT_CP_POST_COPY], cp->postCopyMs);
	}

	if (snap->haveProfile)
	{
		const rt_prof_report_t *rep = &snap->profile;

		RT_StatsSeriesPush (&rt_stats_series_cpu_frame, rep->frameMs);
		RT_StatsSeriesPush (&rt_stats_series_cpu_main, rep->frameMs - rep->waitMs);
		RT_StatsSeriesPush (&rt_stats_series_cpu_wait, rep->waitMs);
		RT_StatsSeriesPush (&rt_stats_series_cpu_draw, rep->ms[RT_PROF_DRAWFRAME]);
		RT_StatsSeriesPush (&rt_stats_series_cpu_draw_average, rep->averageMs[RT_PROF_DRAWFRAME]);
		if (rep->rendererSamples > 0)
			for (i = 0; i < QR_CPU_PASS_COUNT; i++)
				RT_StatsSeriesPush (&rt_stats_series_renderer_cpu[i], rep->rendererMaxMs[i]);

		for (i = 0; i < RT_PROF_COUNT; i++)
			RT_StatsSeriesPush (&rt_stats_series_cpu_slot[i], rep->ms[i]);
	}

	for (i = 0; i < RT_HOST_SPEED_COUNT; i++)
		RT_StatsSeriesPush (&rt_stats_series_host[i], rt_host_speeds_ms[i]);

	RT_StatsSeriesPush (&rt_stats_series_world, rt_world_draw_ms);

	RT_StatsRecordSample (snap);
}

static void RT_StatsFormatMs (char *st, size_t size, float ms)
{
	if (ms >= 100.0f)
		q_snprintf (st, size, "%.0f ms", ms);
	else if (ms >= 10.0f)
		q_snprintf (st, size, "%.1f ms", ms);
	else
		q_snprintf (st, size, "%.2f ms", ms);
}

static void RT_StatsOverlayBudgetMs (const char *label, float ms, const rt_stats_series_t *series, float warn_ms, float crit_ms)
{
	const float shown = (series && series->count > 0) ? series->samples[series->count - 1] : ms;
	char        st[32];

	RT_StatsFormatMs (st, sizeof (st), shown);

	QR_GUI_OverlayBudgetRow (label, st, series ? series->samples : NULL, series ? series->count : 0, warn_ms, crit_ms);
}

static void RT_StatsOverlayFrameMs (const char *label, float ms, const rt_stats_series_t *series)
{
	RT_StatsOverlayBudgetMs (label, ms, series, RT_STATS_FRAME_WARN_MS, RT_STATS_FRAME_CRIT_MS);
}

static void RT_StatsOverlayMs (const char *label, float ms, const rt_stats_series_t *series)
{
	RT_StatsOverlayBudgetMs (label, ms, series, RT_STATS_BUDGET_WARN_MS, RT_STATS_BUDGET_CRIT_MS);
}

static void RT_StatsOverlayNeutralMs (const char *label, float ms, const rt_stats_series_t *series)
{
	const float shown = (series && series->count > 0) ? series->samples[series->count - 1] : ms;
	char        st[32];

	RT_StatsFormatMs (st, sizeof (st), shown);

	QR_GUI_OverlayRow (label, st, series ? series->samples : NULL, series ? series->count : 0, RT_STATS_COLOR_NEUTRAL);
}

static void RT_StatsOverlayCountColor (const char *label, unsigned value, uint32_t color)
{
	char st[32];

	q_snprintf (st, sizeof (st), "%u", value);
	QR_GUI_OverlayRow (label, st, NULL, 0, color);
}

static void RT_StatsOverlayCpuSlotRow (const rt_stats_snapshot_t *snap, int slot)
{
	const rt_prof_report_t *rep = &snap->profile;

	if (slot == RT_PROF_BEGIN)
		RT_StatsOverlayNeutralMs ("begin (gpu wait)", rep->ms[slot], &rt_stats_series_cpu_slot[slot]);
	else
		RT_StatsOverlayMs (RT_ProfSlotName (slot), rep->ms[slot], &rt_stats_series_cpu_slot[slot]);
}

static int RT_StatsFindGpuPass (const char *name)
{
	for (int i = 0; i < QR_GPU_PASS_COUNT; i++)
	{
		const char *passName = qrGetGpuPassName (i);
		if (passName && strcmp (passName, name) == 0)
			return i;
	}
	return -1;
}

static void RT_StatsOverlayGpuPassByName (const rt_stats_snapshot_t *snap, const char *name)
{
	const int idx = RT_StatsFindGpuPass (name);
	if (idx >= 0)
		RT_StatsOverlayMs (qrGetGpuPassName (idx), snap->gpu.gpuPassMs[idx], &rt_stats_series_gpu_pass[idx]);
}

static void RT_StatsOverlayGpuFlags (const rt_stats_snapshot_t *snap)
{
	if (!snap->haveIdTech8Timings)
		return;

	const QrIdTech8GpuTimings *t = &snap->idTech8Timings;
	char                       vramSt[32];

	q_snprintf (vramSt, sizeof (vramSt), "%.1f MiB",
	            (double)t->framebufferAllocatedBytes / (1024.0 * 1024.0));
	QR_GUI_OverlayRow ("FB VRAM", vramSt, NULL, 0, RT_STATS_COLOR_NEUTRAL);
	QR_GUI_OverlayRow ("ASYNC COMP", t->asyncComputeActive ? "on" : "off", NULL, 0, RT_STATS_COLOR_NEUTRAL);
}

static void RT_StatsOverlayPolyNote (void)
{
	char st[128];

	q_snprintf (st, sizeof (st), "wpoly %u/%u epoly %u/%u sky %u/%u", Atomic_LoadUInt32 (&rs_brushpolys),
	            Atomic_LoadUInt32 (&rs_brushpasses), Atomic_LoadUInt32 (&rs_aliaspolys), Atomic_LoadUInt32 (&rs_aliaspasses),
	            Atomic_LoadUInt32 (&rs_skypolys), Atomic_LoadUInt32 (&rs_skypasses));
	QR_GUI_OverlayNote (st);
}

static void RT_StatsOverlayBudgetHost (void)
{
	static const char *const hostLabels[RT_HOST_SPEED_COUNT] = {"TOT", "SERVER", "GFX", "SND"};

	for (int i = 0; i < RT_HOST_SPEED_COUNT; i++)
	{
		if (i == RT_HOST_SPEED_TOTAL || i == RT_HOST_SPEED_GFX)
			RT_StatsOverlayFrameMs (hostLabels[i], rt_host_speeds_ms[i], &rt_stats_series_host[i]);
		else
			RT_StatsOverlayMs (hostLabels[i], rt_host_speeds_ms[i], &rt_stats_series_host[i]);
	}

	RT_StatsOverlayMs ("WORLD", rt_world_draw_ms, &rt_stats_series_world);
}

static qboolean RT_StatsIsSummaryCpuSlot (int slot)
{
	static const int excluded[] = {
		RT_PROF_FRAME, RT_PROF_WAIT, RT_PROF_DRAWFRAME,
		RT_PROF_ENTS_CHUNK_0, RT_PROF_ENTS_CHUNK_1, RT_PROF_ENTS_CHUNK_2,
		RT_PROF_ENTS_CHUNK_3, RT_PROF_ENTS_CHUNK_4, RT_PROF_ENTS_CHUNK_5,
		RT_PROF_BRUSH_CHAIN, RT_PROF_BRUSH_LIGHTS, RT_PROF_BRUSH_PACK, RT_PROF_BRUSH_UPLOAD,
		RT_PROF_ALIAS_POSE, RT_PROF_ALIAS_LIGHTS, RT_PROF_ALIAS_UPLOAD,
		RT_PROF_BRUSH_MATRIX, RT_PROF_BRUSH_STYLES, RT_PROF_BRUSH_CLUSTER,
		RT_PROF_PARTICLES_SIM, RT_PROF_PARTICLES_RESOLVE, RT_PROF_PARTICLES_FILL,
		RT_PROF_PARTICLES_UPLOAD, RT_PROF_FTE_CONVERT,
	};

	for (size_t i = 0; i < sizeof (excluded) / sizeof (excluded[0]); i++)
	{
		if (excluded[i] == slot)
			return false;
	}
	return true;
}

static void RT_StatsOverlaySummaryBudget (const rt_stats_snapshot_t *snap)
{
	const rt_prof_report_t *rep = &snap->profile;

	QR_GUI_OverlaySection ("FRAME BUDGET");
	if (snap->haveGpu && snap->gpu.gpuTimingValid)
		RT_StatsOverlayFrameMs ("GPU TOTAL", snap->gpu.gpuFrameMs, &rt_stats_series_gpu_frame);
	else if (snap->haveGpu)
		QR_GUI_OverlayNote ("GPU timings unavailable");
	else
		QR_GUI_OverlayNote ("the renderer reports no frame stats");

	if (!snap->haveProfile)
	{
		QR_GUI_OverlayNote ("waiting for the first CPU window");
		RT_StatsOverlayBudgetHost ();
		return;
	}

	RT_StatsOverlayFrameMs ("CPU FRAME", rep->frameMs, &rt_stats_series_cpu_frame);
	RT_StatsOverlayFrameMs ("CPU MAIN", rep->frameMs - rep->waitMs, &rt_stats_series_cpu_main);
	RT_StatsOverlayNeutralMs ("CPU WAIT", rep->waitMs, &rt_stats_series_cpu_wait);
	RT_StatsOverlayMs ("qrDrawFrame max", rep->ms[RT_PROF_DRAWFRAME], &rt_stats_series_cpu_draw);
	RT_StatsOverlayMs ("qrDrawFrame avg", rep->averageMs[RT_PROF_DRAWFRAME], &rt_stats_series_cpu_draw_average);
	RT_StatsOverlayBudgetHost ();
}

static void RT_StatsOverlaySummaryGpuHotspots (const rt_stats_snapshot_t *snap)
{
	if (!snap->haveGpu || !snap->gpu.gpuTimingValid)
	{
		QR_GUI_OverlayNote ("GPU hotspots unavailable");
		return;
	}

	int candidates[QR_GPU_PASS_COUNT];
	int count = 0;

	for (int i = 0; i < QR_GPU_PASS_COUNT; i++)
	{
		const char *name = qrGetGpuPassName (i);
		if (name && strncmp (name, "setup_", 6) == 0)
			continue;
		candidates[count++] = i;
	}

	const int showCount = count < 4 ? count : 4;
	for (int k = 0; k < showCount; k++)
	{
		int best = k;
		for (int j = k + 1; j < count; j++)
		{
			if (snap->gpu.gpuPassMs[candidates[j]] > snap->gpu.gpuPassMs[candidates[best]])
				best = j;
		}
		const int tmp = candidates[k];
		candidates[k] = candidates[best];
		candidates[best] = tmp;

		const int idx = candidates[k];
		RT_StatsOverlayMs (qrGetGpuPassName (idx), snap->gpu.gpuPassMs[idx], &rt_stats_series_gpu_pass[idx]);
	}
}

static void RT_StatsOverlaySummaryCpuHotspots (const rt_stats_snapshot_t *snap)
{
	if (!snap->haveProfile)
		return;

	const rt_prof_report_t *rep = &snap->profile;
	int                     candidates[RT_PROF_COUNT];
	int                     count = 0;

	for (int i = 0; i < RT_PROF_COUNT; i++)
	{
		if (RT_StatsIsSummaryCpuSlot (i))
			candidates[count++] = i;
	}

	const int showCount = count < 4 ? count : 4;
	for (int k = 0; k < showCount; k++)
	{
		int best = k;
		for (int j = k + 1; j < count; j++)
		{
			if (rep->ms[candidates[j]] > rep->ms[candidates[best]])
				best = j;
		}
		const int tmp = candidates[k];
		candidates[k] = candidates[best];
		candidates[best] = tmp;

		RT_StatsOverlayCpuSlotRow (snap, candidates[k]);
	}
}

static void RT_StatsOverlaySummary (const rt_stats_snapshot_t *snap)
{
	RT_StatsOverlaySummaryBudget (snap);
	QR_GUI_OverlaySection ("TOP HOTSPOTS");
	RT_StatsOverlaySummaryGpuHotspots (snap);
	RT_StatsOverlaySummaryCpuHotspots (snap);
	RT_StatsOverlayGpuFlags (snap);
}

static void RT_StatsOverlayCpuTasksTab (const rt_stats_snapshot_t *snap)
{
	static const int worldSlots[] = {
		RT_PROF_SETUP, RT_PROF_BEGIN, RT_PROF_MARK, RT_PROF_EFRAGS, RT_PROF_CULL, RT_PROF_CHAIN, RT_PROF_WORLD,
		RT_PROF_SKY, RT_PROF_TELEPORTS, RT_PROF_WMODEL_LIGHTS, RT_PROF_LIGHT_FLUSH, RT_PROF_GRID_REACH, RT_PROF_GUI,
	};
	static const int entitySlots[] = {
		RT_PROF_ENTS, RT_PROF_ENTS_ALIAS, RT_PROF_ENTS_BRUSH, RT_PROF_ENTS_SPRITE,
		RT_PROF_ENTS_CHUNK_0, RT_PROF_ENTS_CHUNK_1, RT_PROF_ENTS_CHUNK_2,
		RT_PROF_ENTS_CHUNK_3, RT_PROF_ENTS_CHUNK_4, RT_PROF_ENTS_CHUNK_5,
		RT_PROF_ALPHA, RT_PROF_VIEWMODEL, RT_PROF_VIEWMODEL_DRAW, RT_PROF_ELIGHTS,
		RT_PROF_PARTICLES, RT_PROF_PARTICLES_SIM, RT_PROF_PARTICLES_RESOLVE,
		RT_PROF_PARTICLES_FILL, RT_PROF_PARTICLES_UPLOAD, RT_PROF_FTE_CONVERT,
	};
	const rt_prof_report_t *rep = &snap->profile;

	QR_GUI_OverlaySection ("SCENE & WORLD");
	if (!snap->haveProfile)
	{
		QR_GUI_OverlayNote ("waiting for the first window");
		QR_GUI_OverlaySection ("ENTITIES & FX");
		QR_GUI_OverlayNote ("waiting for the first window");
		return;
	}

	RT_StatsOverlayFrameMs ("FRAME", rep->frameMs, &rt_stats_series_cpu_frame);
	RT_StatsOverlayFrameMs ("MAIN", rep->frameMs - rep->waitMs, &rt_stats_series_cpu_main);
	RT_StatsOverlayNeutralMs ("WAIT", rep->waitMs, &rt_stats_series_cpu_wait);
	for (int i = 0; i < (int)countof (worldSlots); i++)
		RT_StatsOverlayCpuSlotRow (snap, worldSlots[i]);

	QR_GUI_OverlaySection ("ENTITIES & FX");
	for (int i = 0; i < (int)countof (entitySlots); i++)
		RT_StatsOverlayCpuSlotRow (snap, entitySlots[i]);
}

static void RT_StatsOverlayCpuRhiTab (const rt_stats_snapshot_t *snap)
{
	static const int uploadSlots[] = {
		RT_PROF_ALIAS_POSE, RT_PROF_ALIAS_LIGHTS, RT_PROF_ALIAS_UPLOAD,
		RT_PROF_BRUSH_CHAIN, RT_PROF_BRUSH_MATRIX, RT_PROF_BRUSH_STYLES,
		RT_PROF_BRUSH_CLUSTER, RT_PROF_BRUSH_LIGHTS, RT_PROF_BRUSH_PACK, RT_PROF_BRUSH_UPLOAD,
	};
	const rt_prof_report_t *rep = &snap->profile;
	char                    text[32];

	QR_GUI_OverlaySection ("DRAWFRAME RHI (avg/max)");
	if (!snap->haveProfile)
	{
		QR_GUI_OverlayNote ("waiting for the first window");
	}
	else
	{
		RT_StatsOverlayMs ("qrDrawFrame max", rep->ms[RT_PROF_DRAWFRAME], &rt_stats_series_cpu_draw);
		RT_StatsOverlayMs ("qrDrawFrame avg", rep->averageMs[RT_PROF_DRAWFRAME], &rt_stats_series_cpu_draw_average);
		QR_GUI_OverlayNote ("avg/max in ms");
		if (rep->rendererSamples == 0)
		{
			QR_GUI_OverlayNote ("renderer timings not collected");
		}
		else
		{
			for (int i = 0; i < QR_CPU_PASS_COUNT; i++)
			{
				q_snprintf (text, sizeof (text), "%.2f/%.2f", rep->rendererAverageMs[i], rep->rendererMaxMs[i]);
				QR_GUI_OverlayBudgetRow (qrGetCpuPassName (i), text, rt_stats_series_renderer_cpu[i].samples,
				                         rt_stats_series_renderer_cpu[i].count, RT_STATS_BUDGET_WARN_MS,
				                         RT_STATS_BUDGET_CRIT_MS);
			}
			if (snap->haveGpu && snap->gpu.renderedUiOnly)
				QR_GUI_OverlayNote ("UI-only frame (no world)");
		}
	}

	QR_GUI_OverlaySection ("UPLOAD & PACK SLOTS");
	if (snap->haveProfile)
	{
		for (int i = 0; i < (int)countof (uploadSlots); i++)
			RT_StatsOverlayCpuSlotRow (snap, uploadSlots[i]);
	}
	else
	{
		QR_GUI_OverlayNote ("waiting for the first window");
	}

	if (snap->haveGpu)
	{
		RT_StatsOverlayCountColor ("dyn blas builds", snap->gpu.dynamicBlasBuilds, RT_STATS_COLOR_NEUTRAL);
		RT_StatsOverlayCountColor ("dyn blas recreates", snap->gpu.dynamicBlasRecreations,
		                           snap->gpu.dynamicBlasRecreations > 0 ? 0xFF4D4DFFu : RT_STATS_COLOR_NEUTRAL);
		RT_StatsOverlayMs ("dyn blas ms", snap->gpu.dynamicBlasCreateMs, &rt_stats_series_dyn_blas_ms);
	}

	RT_StatsOverlayPolyNote ();
}

static void RT_StatsOverlayGpuLightTab (const rt_stats_snapshot_t *snap)
{
	static const char *const lightPasses[] = {
		"setup", "setup_blas", "setup_tlas", "setup_preproc",
		"clouds", "sky", "primary", "decals", "godrays",
		"reflrefr", "reflgodr", "gradient", "direct", "indirect",
	};

	QR_GUI_OverlaySection ("TRACE & DIRECT");
	if (!snap->haveGpu)
		QR_GUI_OverlayNote ("the renderer reports no frame stats");
	else if (!snap->gpu.gpuTimingValid)
		QR_GUI_OverlayNote ("pass timings not collected");
	else
	{
		RT_StatsOverlayFrameMs ("RHI TOTAL", snap->gpu.gpuFrameMs, &rt_stats_series_gpu_frame);
		for (int i = 0; i < (int)countof (lightPasses); i++)
			RT_StatsOverlayGpuPassByName (snap, lightPasses[i]);
	}

	QR_GUI_OverlaySection ("GI / VOLUMES / SKY");
	if (!snap->haveIdTech8Timings)
	{
		QR_GUI_OverlayNote ("id Tech 8 timings unavailable");
		return;
	}

	RT_StatsOverlayGpuFlags (snap);
	if (snap->idTech8Timings.valid)
	{
		const QrIdTech8GpuTimings *t = &snap->idTech8Timings;

		RT_StatsOverlayMs ("direct restir", t->directRestirMs, &rt_stats_series_id8[RT_ID8_DIRECT_RESTIR]);
		RT_StatsOverlayMs ("grid build", t->lightGridMs, &rt_stats_series_id8[RT_ID8_GRID_BUILD]);
		RT_StatsOverlayMs ("lv trace", t->lightVolumeTraceMs, &rt_stats_series_id8[RT_ID8_LV_TRACE]);
		RT_StatsOverlayMs ("lv shade", t->lightVolumeShadeMs, &rt_stats_series_id8[RT_ID8_LV_SHADE]);
		RT_StatsOverlayMs ("lv integ", t->lightVolumeIntegrateMs, &rt_stats_series_id8[RT_ID8_LV_INTEG]);
		RT_StatsOverlayMs ("froxels", t->froxelsMs, &rt_stats_series_id8[RT_ID8_FROXELS]);
		RT_StatsOverlayMs ("fg trace", t->finalGatherMs, &rt_stats_series_id8[RT_ID8_FG_TRACE]);
		RT_StatsOverlayMs ("fg denoise", t->giDenoiseMs, &rt_stats_series_id8[RT_ID8_FG_DENOISE]);
		RT_StatsOverlayMs ("fg upscale", t->giUpscaleMs, &rt_stats_series_id8[RT_ID8_FG_UPSCALE]);
		RT_StatsOverlayMs ("ind spec", t->indSpecHiZMs + t->indSpecTraceMs + t->indSpecUpscaleMs,
		                   &rt_stats_series_id8[RT_ID8_IND_SPEC]);
		RT_StatsOverlayMs ("ssdo", t->ssdoTraceMs + t->ssdoDenoiseMs, &rt_stats_series_id8[RT_ID8_SSDO]);
		RT_StatsOverlayMs ("gi compose", t->streamlinedComposeMs, &rt_stats_series_id8[RT_ID8_GI_COMPOSE]);
	}
	else
	{
		QR_GUI_OverlayNote ("id Tech 8 timers not collected");
	}
}

static void RT_StatsOverlayGpuPostTab (const rt_stats_snapshot_t *snap)
{
	QR_GUI_OverlaySection ("COMPOSE & PARTICLES");
	if (!snap->haveGpu)
	{
		QR_GUI_OverlayNote ("the renderer reports no frame stats");
	}
	else if (!snap->gpu.gpuTimingValid)
	{
		QR_GUI_OverlayNote ("pass timings not collected");
	}
	else
	{
		RT_StatsOverlayFrameMs ("RHI TOTAL", snap->gpu.gpuFrameMs, &rt_stats_series_gpu_frame);
		RT_StatsOverlayGpuPassByName (snap, "particles");
		RT_StatsOverlayGpuPassByName (snap, "compose");

		if (snap->haveComposePostTimings && snap->composePostTimings.valid)
		{
			const QrComposePostGpuTimings *cp = &snap->composePostTimings;

			RT_StatsOverlayMs ("cmp temporal", cp->composeTemporalMs, &rt_stats_series_cp[RT_CP_TEMPORAL]);
			RT_StatsOverlayMs ("cmp atrous", cp->composeAtrousMs, &rt_stats_series_cp[RT_CP_ATROUS]);
			RT_StatsOverlayMs ("cmp overlay", cp->composeOverlayMs, &rt_stats_series_cp[RT_CP_OVERLAY]);
			RT_StatsOverlayMs ("cmp optical", cp->composeOpticalMs, &rt_stats_series_cp[RT_CP_OPTICAL]);
			RT_StatsOverlayMs ("cmp flare", cp->composeFlareMs, &rt_stats_series_cp[RT_CP_FLARE]);
		}
		else
		{
			QR_GUI_OverlayNote ("compose subtimers unavailable");
		}
	}

	QR_GUI_OverlaySection ("UPSCALE, POST & UI");
	if (!snap->haveGpu)
	{
		QR_GUI_OverlayNote ("the renderer reports no frame stats");
		return;
	}
	if (!snap->gpu.gpuTimingValid)
	{
		QR_GUI_OverlayNote ("pass timings not collected");
		return;
	}

	RT_StatsOverlayGpuPassByName (snap, "upscale");
	RT_StatsOverlayGpuPassByName (snap, "post");
	if (snap->haveComposePostTimings && snap->composePostTimings.valid)
	{
		const QrComposePostGpuTimings *cp = &snap->composePostTimings;

		RT_StatsOverlayMs ("post finish", cp->postFinishMs, &rt_stats_series_cp[RT_CP_POST_FINISH]);
		RT_StatsOverlayMs ("post copy", cp->postCopyMs, &rt_stats_series_cp[RT_CP_POST_COPY]);
	}
	RT_StatsOverlayGpuPassByName (snap, "ui");
	RT_StatsOverlayGpuPassByName (snap, "postui");
	RT_StatsOverlayGpuPassByName (snap, "present");

	if (snap->haveIdTech8Timings)
	{
		char vramSt[32];

		q_snprintf (vramSt, sizeof (vramSt), "%.1f MiB",
		            (double)snap->idTech8Timings.framebufferAllocatedBytes / (1024.0 * 1024.0));
		QR_GUI_OverlayRow ("FB VRAM", vramSt, NULL, 0, RT_STATS_COLOR_NEUTRAL);
	}
}

static void RT_StatsOverlayRaysWorldTab (const rt_stats_snapshot_t *snap)
{
	QR_GUI_OverlaySection ("RAYS & API CALLS");
	if (snap->haveGpu)
	{
		RT_StatsOverlayCountColor ("RAYS", snap->gpu.raysTotal, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("PRIMARY", snap->gpu.raysPerCategory[0], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("REFL/REFR", snap->gpu.raysPerCategory[1], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("INDIRECT", snap->gpu.raysPerCategory[2], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("SHADOW DIR", snap->gpu.raysPerCategory[3], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("SHADOW IND", snap->gpu.raysPerCategory[4], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("PARTICLES", snap->gpu.raysPerCategory[5], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("CACHE HIT", snap->gpu.raysPerCategory[6], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("CACHE MISS", snap->gpu.raysPerCategory[7], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("CACHE ACT", snap->gpu.raysPerCategory[8], RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor ("CALLS", snap->gpu.apiCalls, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor (" geometry", snap->gpu.apiCallsGeometry, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor (" raster", snap->gpu.apiCallsRasterized, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor (" lights", snap->gpu.apiCallsLights, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor (" other",
			snap->gpu.apiCalls - snap->gpu.apiCallsGeometry - snap->gpu.apiCallsRasterized - snap->gpu.apiCallsLights,
			RT_STATS_COLOR_WHITE);
	}
	else
	{
		QR_GUI_OverlayNote ("the renderer reports no frame stats");
	}

	QR_GUI_OverlaySection ("WORLD & PARTICLES");
	if (snap->haveWorld)
	{
		const rt_world_report_t *w = &snap->world;
		char                     st[64];

		RT_StatsOverlayCountColor ("CLUSTERS", (unsigned)w->clusters, RT_STATS_COLOR_WHITE);
		q_snprintf (st, sizeof (st), "%d / %d", w->skyTracing, w->clusters);
		QR_GUI_OverlayRow ("SUN TRACE", st, NULL, 0, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor (" sky holds", (unsigned)w->skyHolding, RT_STATS_COLOR_WHITE);
		q_snprintf (st, sizeof (st), "%dx%dx%d", w->volumeDims[0], w->volumeDims[1], w->volumeDims[2]);
		QR_GUI_OverlayRow ("VOLUME", st, NULL, 0, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor (" texels", (unsigned)w->volumeTexels, RT_STATS_COLOR_WHITE);
		RT_StatsOverlayCountColor (" empty", (unsigned)w->volumeEmpty, RT_STATS_COLOR_WHITE);
	}
	else
	{
		QR_GUI_OverlayNote ("no map loaded");
	}

	{
		const rt_prof_report_t *rep = &snap->profile;
		const int classic = snap->haveProfile ? rep->particlesClassic : rt_particles_classic;
		const int fte = snap->haveProfile ? rep->particlesFte : rt_particles_fte;
		const int smoke = snap->haveProfile ? rep->particlesSmoke : rt_particles_smoke;
		const int verts = snap->haveProfile ? rep->particlesVertices : rt_particles_vertices;
		const int dropped = snap->haveProfile ? rep->particlesDropped : rt_particles_dropped;

		RT_StatsOverlayCountColor ("PART CLASSIC", (unsigned)classic, RT_STATS_COLOR_NEUTRAL);
		RT_StatsOverlayCountColor ("PART FTE", (unsigned)fte, RT_STATS_COLOR_NEUTRAL);
		RT_StatsOverlayCountColor ("PART SMOKE", (unsigned)smoke, RT_STATS_COLOR_NEUTRAL);
		RT_StatsOverlayCountColor ("PART VERTS", (unsigned)verts, RT_STATS_COLOR_NEUTRAL);
		RT_StatsOverlayCountColor ("PART DROPPED", (unsigned)dropped,
		                           dropped > 0 ? 0xFF4D4DFFu : RT_STATS_COLOR_NEUTRAL);
	}

	RT_StatsOverlayPolyNote ();
}

void RT_StatsGuiReset (void)
{
	rt_stats_overlay_enabled = 0;
	rt_stats_overlay_sampled = false;
	RT_StatsSeriesResetAll ();
}

void RT_StatsDrawGui (void)
{
	const qboolean             enabled = RT_StatsEnabled ();
	const rt_stats_snapshot_t *snap = &rt_stats_overlay_snap;
	char                       title[64];
	double                     now;
	double                     interval;

	if (!QR_GUI_Ready ())
		return;

	interval = CLAMP (0.05, CVAR_TO_FLOAT (rt_stats_interval), 0.2);

	if (!(interval >= 0.05 && interval <= 0.2))
		interval = 0.2;

	now = Sys_DoubleTime ();

	if ((enabled ? 1u : 0u) != rt_stats_overlay_enabled)
	{
		rt_stats_overlay_enabled = enabled ? 1u : 0u;
		rt_stats_overlay_sampled = false;
		RT_StatsSeriesResetAll ();
	}

	if (!enabled && !RT_StatsRecording ())
		return;

	if (!rt_stats_overlay_sampled || now >= rt_stats_overlay_next)
	{
		RT_StatsOverlaySample ();
		rt_stats_overlay_next = now + interval;
	}

	if (!enabled)
		return;

	title[0] = 0;
	if (snap->haveGpu)
		q_snprintf (title, sizeof (title), "%.1f FPS", snap->gpu.fpsX10 / 10.0f);
	else if (snap->haveProfile)
		q_snprintf (title, sizeof (title), "%.1f FPS", snap->profile.fps);

	const int tab = RT_StatsActiveTab ();
	QR_GUI_OverlayBegin ("##rt_stats", 8.0f, 8.0f, 0.68f, title[0] ? title : NULL, 2);
	QR_GUI_OverlayTabBar (rt_stats_tab_labels, RT_STATS_TAB_COUNT, tab,
	                      "Ctrl+Shift+Left/Right or 1..6: switch tab   rt_stats 0: hide");

	switch (tab)
	{
	case RT_STATS_TAB_SUMMARY:
		RT_StatsOverlaySummary (snap);
		break;
	case RT_STATS_TAB_CPU_TASKS:
		RT_StatsOverlayCpuTasksTab (snap);
		break;
	case RT_STATS_TAB_CPU_RHI:
		RT_StatsOverlayCpuRhiTab (snap);
		break;
	case RT_STATS_TAB_GPU_LIGHT:
		RT_StatsOverlayGpuLightTab (snap);
		break;
	case RT_STATS_TAB_GPU_POST:
		RT_StatsOverlayGpuPostTab (snap);
		break;
	case RT_STATS_TAB_RAYS_WORLD:
		RT_StatsOverlayRaysWorldTab (snap);
		break;
	default:
		break;
	}

	QR_GUI_OverlayEnd ();
}
