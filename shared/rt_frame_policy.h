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

#ifndef RT_FRAME_POLICY_H
#define RT_FRAME_POLICY_H

#include <stdint.h>

static inline int RT_ShouldRenderUiOnly(int hasWorld, int fullySignedOn)
{
    return !hasWorld || !fullySignedOn;
}

static inline int RT_ShouldSkipConsoleDraw(int menuActive, int consoleForced, float menuOpacity)
{
    return menuActive && consoleForced && menuOpacity >= 1.0f;
}

static inline int RT_EndTaskResultMergesNow(unsigned pendingSerial, unsigned resultSerial)
{
    return pendingSerial != 0 && pendingSerial == resultSerial;
}

static inline int RT_EndFrameConsumesEarlyResult(unsigned frameSerial, unsigned finishedSerial)
{
    return frameSerial != 0 && frameSerial == finishedSerial;
}

static inline int RT_CacheGenerationStale(unsigned threadGeneration, unsigned globalGeneration)
{
    return threadGeneration != globalGeneration;
}

static inline int RT_ReportTakeRun(unsigned *active)
{
    if (!*active)
        return 0;

    *active = 0;
    return 1;
}

typedef struct rt_render_clock_s
{
    double      frame_time;
    double      last_cl_time;
    uint32_t    last_ticks;
    int         initialized;
    const void *world_key;
} rt_render_clock_t;

static inline int RT_RenderClockHeld(int clPaused, int photoCamFrozen, int observerFrozen)
{
    return clPaused || photoCamFrozen || observerFrozen;
}

static inline double RT_RenderClockStep(rt_render_clock_t *clock,
                                        const void        *worldKey,
                                        double             clTimeSec,
                                        uint32_t           nowTicksMs,
                                        int                heldClock)
{
    if (!clock->initialized || clock->world_key != worldKey || clTimeSec + 0.1 < clock->last_cl_time)
    {
        clock->frame_time = clTimeSec;
        clock->initialized = 1;
        clock->world_key = worldKey;
    }
    else if (!heldClock)
    {
        const uint32_t deltaMs = nowTicksMs - clock->last_ticks;
        clock->frame_time += (double)deltaMs / 1000.0;
    }

    clock->last_ticks = nowTicksMs;
    clock->last_cl_time = clTimeSec;
    return clock->frame_time;
}

static inline int RT_ShouldSendClientMoveCmd(int freeCameraActive)
{
    return !freeCameraActive;
}

static inline int RT_ResolveVsyncModeForFrameGen(int requestedVsyncMode, int vsyncOnValue, int frameGenActive)
{
    return frameGenActive ? vsyncOnValue : requestedVsyncMode;
}

static inline int RT_CanChangeVsyncMode(int frameGenActive)
{
    return !frameGenActive;
}

#endif
