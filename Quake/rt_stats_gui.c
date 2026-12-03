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

#define RT_STATS_HISTORY 60

#define RT_STATS_COLOR_TOTAL   0xFFFF4D0Du
#define RT_STATS_COLOR_NEUTRAL 0xFFD3D3D3u
#define RT_STATS_COLOR_WHITE   0xFFFFFFFFu

#define RT_STATS_BUDGET_WARN_MS 5.5f
#define RT_STATS_BUDGET_CRIT_MS 11.1f

typedef struct
{
	float samples[RT_STATS_HISTORY];
	int   count;
} rt_stats_series_t;

static rt_stats_series_t rt_stats_series_gpu_frame;
static rt_stats_series_t rt_stats_series_gpu_pass[QR_GPU_PASS_COUNT];
static rt_stats_series_t rt_stats_series_cpu_frame;
static rt_stats_series_t rt_stats_series_cpu_main;
static rt_stats_series_t rt_stats_series_cpu_wait;
static rt_stats_series_t rt_stats_series_cpu_draw;
static rt_stats_series_t rt_stats_series_cpu_draw_average;
static rt_stats_series_t rt_stats_series_renderer_cpu[QR_CPU_PASS_COUNT];
static rt_stats_series_t rt_stats_series_cpu_slot[RT_PROF_COUNT];
static rt_stats_series_t rt_stats_series_host[RT_HOST_SPEED_COUNT];
static rt_stats_series_t rt_stats_series_world;

static rt_stats_snapshot_t rt_stats_overlay_snap;
static qboolean             rt_stats_overlay_sampled;
static double               rt_stats_overlay_next;
static unsigned             rt_stats_overlay_panels;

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

	if (snap->haveGpu && snap->gpu.gpuTimingValid)
	{
		RT_StatsSeriesPush (&rt_stats_series_gpu_frame, snap->gpu.gpuFrameMs);
		for (i = 0; i < QR_GPU_PASS_COUNT; i++)
			RT_StatsSeriesPush (&rt_stats_series_gpu_pass[i], snap->gpu.gpuPassMs[i]);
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

static void RT_StatsOverlayMs (const char *label, float ms, const rt_stats_series_t *series)
{
	const float shown = (series && series->count > 0) ? series->samples[series->count - 1] : ms;
	char        st[32];

	RT_StatsFormatMs (st, sizeof (st), shown);

	QR_GUI_OverlayBudgetRow (label, st, series ? series->samples : NULL, series ? series->count : 0, RT_STATS_BUDGET_WARN_MS,
	                         RT_STATS_BUDGET_CRIT_MS);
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

static void RT_StatsOverlayCount (const char *label, unsigned value)
{
	RT_StatsOverlayCountColor (label, value, RT_STATS_COLOR_TOTAL);
}

static void RT_StatsOverlayRays (const rt_stats_snapshot_t *snap)
{
	RT_StatsOverlayCountColor ("RAYS", snap->gpu.raysTotal, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor ("PRIMARY", snap->gpu.raysPerCategory[0], RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor ("REFL/REFR", snap->gpu.raysPerCategory[1], RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor ("INDIRECT", snap->gpu.raysPerCategory[2], RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor ("SHADOW DIR", snap->gpu.raysPerCategory[3], RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor ("SHADOW IND", snap->gpu.raysPerCategory[4], RT_STATS_COLOR_WHITE);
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

static void RT_StatsOverlayGpu (const rt_stats_snapshot_t *snap)
{
	int i;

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

	RT_StatsOverlayMs ("RHI TOTAL", snap->gpu.gpuFrameMs, &rt_stats_series_gpu_frame);

	for (i = 0; i < QR_GPU_PASS_COUNT; i++)
		RT_StatsOverlayMs (qrGetGpuPassName (i), snap->gpu.gpuPassMs[i], &rt_stats_series_gpu_pass[i]);

	if (snap->haveIdTech8Timings)
	{
		const QrIdTech8GpuTimings *t = &snap->idTech8Timings;
		char                       vramSt[32];

		q_snprintf (vramSt, sizeof (vramSt), "%.1f MiB",
		            (double)t->framebufferAllocatedBytes / (1024.0 * 1024.0));
		QR_GUI_OverlayRow ("FB VRAM", vramSt, NULL, 0, RT_STATS_COLOR_NEUTRAL);
		QR_GUI_OverlayRow ("ASYNC COMP", t->asyncComputeActive ? "on" : "off", NULL, 0,
		                   RT_STATS_COLOR_NEUTRAL);
		if (t->valid)
		{
			RT_StatsOverlayNeutralMs (" grid build", t->lightGridMs, NULL);
			RT_StatsOverlayNeutralMs (" lv trace", t->lightVolumeTraceMs, NULL);
			RT_StatsOverlayNeutralMs (" lv shade", t->lightVolumeShadeMs, NULL);
			RT_StatsOverlayNeutralMs (" lv integ", t->lightVolumeIntegrateMs, NULL);
			RT_StatsOverlayNeutralMs (" fg trace", t->finalGatherMs, NULL);
			RT_StatsOverlayNeutralMs (" fg filter", t->giDenoiseMs + t->giUpscaleMs, NULL);
			RT_StatsOverlayNeutralMs (" ind spec", t->indSpecHiZMs + t->indSpecTraceMs + t->indSpecUpscaleMs, NULL);
			RT_StatsOverlayNeutralMs (" ssdo", t->ssdoTraceMs + t->ssdoDenoiseMs, NULL);
		}
	}
}

static void RT_StatsOverlayCpuSlotRow (const rt_stats_snapshot_t *snap, int slot)
{
	const rt_prof_report_t *rep = &snap->profile;

	if (slot == RT_PROF_BEGIN)
		RT_StatsOverlayNeutralMs ("begin (gpu wait)", rep->ms[slot], &rt_stats_series_cpu_slot[slot]);
	else
		RT_StatsOverlayMs (RT_ProfSlotName (slot), rep->ms[slot], &rt_stats_series_cpu_slot[slot]);
}

static const int *RT_StatsCpuSlots (int *count)
{
	static int slots[RT_PROF_COUNT];
	static int slotCount = -1;

	if (slotCount < 0)
	{
		int n = 0;

		for (int i = 0; i < RT_PROF_COUNT; i++)
		{
			if (i == RT_PROF_FRAME || i == RT_PROF_WAIT || i == RT_PROF_DRAWFRAME)
				continue;

			slots[n++] = i;
		}

		slotCount = n;
	}

	*count = slotCount;
	return slots;
}

static void RT_StatsOverlayCpu (const rt_stats_snapshot_t *snap)
{
	const rt_prof_report_t *rep = &snap->profile;
	char                    st[64];
	int                     slotCount;
	const int              *slots;

	if (!snap->haveProfile)
	{
		QR_GUI_OverlayNote ("waiting for the first window");
		return;
	}

	RT_StatsOverlayMs ("FRAME", rep->frameMs, &rt_stats_series_cpu_frame);
	RT_StatsOverlayMs ("MAIN", rep->frameMs - rep->waitMs, &rt_stats_series_cpu_main);
	RT_StatsOverlayNeutralMs ("WAIT", rep->waitMs, &rt_stats_series_cpu_wait);
	RT_StatsOverlayMs ("qrDrawFrame max", rep->ms[RT_PROF_DRAWFRAME], &rt_stats_series_cpu_draw);
	RT_StatsOverlayMs ("qrDrawFrame avg", rep->averageMs[RT_PROF_DRAWFRAME], &rt_stats_series_cpu_draw_average);

	slots = RT_StatsCpuSlots (&slotCount);

	for (int i = 0; i < (slotCount + 1) / 2; i++)
		RT_StatsOverlayCpuSlotRow (snap, slots[i]);

	const int cacheFrames = rep->clusterCacheHits + rep->clusterCacheMisses;

	if (cacheFrames > 0)
	{
		q_snprintf (st, sizeof (st), "clust cache %3i%% of %i", (100 * rep->clusterCacheHits) / cacheFrames, cacheFrames);
		QR_GUI_OverlayNote (st);
	}

	q_snprintf (st, sizeof (st), "clust miss set %i move %i other %i", rep->clusterMissSet, rep->clusterMissMove,
	            rep->clusterMissOther);
	QR_GUI_OverlayNote (st);

	q_snprintf (st, sizeof (st), "clust grants %i denied %i gated %i", rep->clusterGrants, rep->clusterDenied, rep->clusterGated);
	QR_GUI_OverlayNote (st);

	q_snprintf (st, sizeof (st), "clust lights %i add %i drop %i", rep->clusterLights, rep->clusterAttempts,
	            rep->clusterDropped);
	QR_GUI_OverlayNote (st);
}

static void RT_StatsOverlayCpuSlotsTail (const rt_stats_snapshot_t *snap)
{
	int        slotCount;
	const int *slots;

	if (!snap->haveProfile)
		return;

	slots = RT_StatsCpuSlots (&slotCount);

	for (int i = (slotCount + 1) / 2; i < slotCount; i++)
		RT_StatsOverlayCpuSlotRow (snap, slots[i]);
}

static void RT_StatsOverlayRendererCpu (const rt_stats_snapshot_t *snap)
{
	const rt_prof_report_t *rep = &snap->profile;
	char                   text[32];
	int                    i;

	QR_GUI_OverlayNote ("avg/max in ms");
	if (!snap->haveProfile || rep->rendererSamples == 0)
	{
		QR_GUI_OverlayNote ("timings not collected");
		return;
	}

	for (i = 0; i < QR_CPU_PASS_COUNT; i++)
	{
		q_snprintf (text, sizeof (text), "%.2f/%.2f", rep->rendererAverageMs[i], rep->rendererMaxMs[i]);
		QR_GUI_OverlayBudgetRow (qrGetCpuPassName (i), text, rt_stats_series_renderer_cpu[i].samples,
		                         rt_stats_series_renderer_cpu[i].count, RT_STATS_BUDGET_WARN_MS, RT_STATS_BUDGET_CRIT_MS);
	}
	if (snap->haveGpu && snap->gpu.renderedUiOnly)
		QR_GUI_OverlayNote ("UI-only frame (no world)");
}

static void RT_StatsOverlayBudget (void)
{
	static const char *const hostLabels[RT_HOST_SPEED_COUNT] = {"TOT", "SERVER", "GFX", "SND"};
	char                     st[128];
	int                      i;

	for (i = 0; i < RT_HOST_SPEED_COUNT; i++)
		RT_StatsOverlayMs (hostLabels[i], rt_host_speeds_ms[i], &rt_stats_series_host[i]);

	RT_StatsOverlayMs ("WORLD", rt_world_draw_ms, &rt_stats_series_world);

	q_snprintf (st, sizeof (st), "wpoly %u/%u epoly %u/%u sky %u/%u", Atomic_LoadUInt32 (&rs_brushpolys),
	            Atomic_LoadUInt32 (&rs_brushpasses), Atomic_LoadUInt32 (&rs_aliaspolys), Atomic_LoadUInt32 (&rs_aliaspasses),
	            Atomic_LoadUInt32 (&rs_skypolys), Atomic_LoadUInt32 (&rs_skypasses));
	QR_GUI_OverlayNote (st);
}

void RT_StatsGuiReset (void)
{
	rt_stats_overlay_panels = 0;
	rt_stats_overlay_sampled = false;
	RT_StatsSeriesResetAll ();
}

static void RT_StatsOverlayWorld (const rt_stats_snapshot_t *snap)
{
	const rt_world_report_t *w = &snap->world;
	char                     st[64];

	if (!snap->haveWorld)
	{
		QR_GUI_OverlayNote ("no map loaded");
		return;
	}

	RT_StatsOverlayCountColor ("CLUSTERS", (unsigned)w->clusters, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor (" no row", (unsigned)w->clustersWithoutRow, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor ("PVS ROW", (unsigned)w->rowBytes, RT_STATS_COLOR_WHITE);
	q_snprintf (st, sizeof (st), "%.1f K", w->visdataBytes / 1024.0);
	QR_GUI_OverlayRow ("VISDATA", st, NULL, 0, RT_STATS_COLOR_WHITE);
	q_snprintf (st, sizeof (st), "%d / %d", w->skyTracing, w->clusters);
	QR_GUI_OverlayRow ("SUN TRACE", st, NULL, 0, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor (" sky holds", (unsigned)w->skyHolding, RT_STATS_COLOR_WHITE);
	q_snprintf (st, sizeof (st), "%dx%dx%d", w->volumeDims[0], w->volumeDims[1], w->volumeDims[2]);
	QR_GUI_OverlayRow ("VOLUME", st, NULL, 0, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor (" texels", (unsigned)w->volumeTexels, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor (" empty", (unsigned)w->volumeEmpty, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor ("LIGHTS", (unsigned)w->lightsRegistered, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor (" dropped", (unsigned)w->lightsDropped, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor (" granted", (unsigned)w->slotsGranted, RT_STATS_COLOR_WHITE);
	RT_StatsOverlayCountColor (" denied", (unsigned)w->slotsDenied, RT_STATS_COLOR_WHITE);
	q_snprintf (st, sizeof (st), "%d / %d / %d", w->demandMax, w->demandMedian, w->demandP95);
	QR_GUI_OverlayRow ("DEMAND", st, NULL, 0, RT_STATS_COLOR_WHITE);
}

void RT_StatsDrawGui (void)
{
	const unsigned             panels = CVAR_TO_UINT32 (rt_stats_panels);
	const rt_stats_snapshot_t *snap = &rt_stats_overlay_snap;
	const qboolean             rays = (panels & (1u << (RT_STATS_RAYS - 1))) != 0;
	const qboolean             passes = (panels & (1u << (RT_STATS_PASSES - 1))) != 0;
	const qboolean             profile = (panels & (1u << (RT_STATS_PROFILE - 1))) != 0;
	const qboolean             world = (panels & (1u << (RT_STATS_WORLD - 1))) != 0;
	char                       title[64];
	double                     now;
	double                     interval;

	if (!QR_GUI_Ready ())
		return;

	interval = CLAMP (0.05, CVAR_TO_FLOAT (rt_stats_interval), 0.2);

	if (!(interval >= 0.05 && interval <= 0.2))
		interval = 0.2;

	now = Sys_DoubleTime ();

	if (panels != rt_stats_overlay_panels)
	{
		rt_stats_overlay_panels = panels;
		rt_stats_overlay_sampled = false;
		RT_StatsSeriesResetAll ();
	}

	if (!panels && !RT_StatsRecording ())
		return;

	if (!rt_stats_overlay_sampled || now >= rt_stats_overlay_next)
	{
		RT_StatsOverlaySample ();
		rt_stats_overlay_next = now + interval;
	}

	if (!panels)
		return;

	title[0] = 0;
	if (snap->haveGpu)
		q_snprintf (title, sizeof (title), "%.1f FPS", snap->gpu.fpsX10 / 10.0f);
	else if (snap->haveProfile)
		q_snprintf (title, sizeof (title), "%.1f FPS", snap->profile.fps);

	const int columns = (profile ? 4 : 0) + (passes ? 1 : 0) + (rays ? 1 : 0) + (world ? 1 : 0);
	QR_GUI_OverlayBegin ("##rt_stats", 8.0f, 8.0f, 0.62f, title[0] ? title : NULL, columns);

	if (profile)
	{
		QR_GUI_OverlaySection ("CPU max");
		RT_StatsOverlayCpu (snap);
		QR_GUI_OverlaySection ("CPU slots");
		RT_StatsOverlayCpuSlotsTail (snap);
		QR_GUI_OverlaySection ("DRAWFRAME CPU");
		RT_StatsOverlayRendererCpu (snap);
	}

	if (passes)
	{
		QR_GUI_OverlaySection ("GPU");
		RT_StatsOverlayGpu (snap);
	}

	if (rays)
	{
		QR_GUI_OverlaySection ("RAYS");
		if (snap->haveGpu)
			RT_StatsOverlayRays (snap);
		else
			QR_GUI_OverlayNote ("the renderer reports no frame stats");
	}

	if (profile)
	{
		QR_GUI_OverlaySection ("HOST / WORLD");
		RT_StatsOverlayBudget ();
	}

	if (world)
	{
		QR_GUI_OverlaySection ("WORLD");
		RT_StatsOverlayWorld (snap);
	}

	QR_GUI_OverlayEnd ();
}
