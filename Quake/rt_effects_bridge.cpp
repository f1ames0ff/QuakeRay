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

#include "rt_effects_bridge.h"

#include <qray/level_effects.h>

#include "qr_spatial_adapter.h"

// qr_spatial_adapter.h redirects the qr* names of host files to the unit-converting
// wrappers. The runtime already works in meters, so it must call the SDK itself.
#undef qrUploadRasterizedGeometry
#undef qrUploadParticleEmitters
#undef qrSetVectorFieldVolumes
#undef qrSpawnParticleBurst

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// qr_spatial_adapter.h redirects the qr* names of host files to the unit-converting
// wrappers. The runtime already works in meters, so it must call the SDK itself.
#undef qrUploadRasterizedGeometry
#undef qrUploadParticleEmitters
#undef qrSetVectorFieldVolumes
#undef qrSpawnParticleBurst

namespace
{

constexpr float kU2M = QR_QUAKE_UNIT_IN_METERS;
constexpr float kM2U = 1.0f / QR_QUAKE_UNIT_IN_METERS;

struct State
{
    qray::fx::Runtime                 runtime;
    std::vector<qray::fx::LevelEffect> effects;
    std::atomic<bool>                 hasActiveEffects{false};
    rtfx_point_in_solid_fn            solid = nullptr;
    rtfx_cluster_at_fn                cluster = nullptr;
    bool                              gpuCleared = true;
    std::recursive_mutex              lock;
    std::vector<qray::fx::Observation> scratch;
};

State *g_state = nullptr;

struct Guard
{
    std::recursive_mutex *m;
    Guard() : m(g_state ? &g_state->lock : nullptr)
    {
        if (m)
        {
            m->lock();
        }
    }
    ~Guard()
    {
        if (m)
        {
            m->unlock();
        }
    }
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
};

bool PointInSolidMeters(const float p[3], void *)
{
    const float u[3] = { p[0] * kM2U, p[1] * kM2U, p[2] * kM2U };
    return g_state && g_state->solid && g_state->solid(u) != 0;
}

uint32_t ClusterAtMeters(const float p[3], void *)
{
    const float u[3] = { p[0] * kM2U, p[1] * kM2U, p[2] * kM2U };
    return g_state && g_state->cluster ? g_state->cluster(u) : 0u;
}

void ToMeters(const float in[3], float out[3])
{
    out[0] = in[0] * kU2M;
    out[1] = in[1] * kU2M;
    out[2] = in[2] * kU2M;
}

void RebuildRuntimeFromEffectsLocked()
{
    if (!g_state)
    {
        return;
    }
    std::vector<qray::fx::CustomEmitter> emitters;
    std::vector<qray::fx::SuppressionZone> zones;
    qray::fx::BuildRuntimeTablesFromLevelEffects(g_state->effects, emitters, zones,
                                                 ClusterAtMeters, nullptr);
    const bool anyFx = !emitters.empty() || !zones.empty();
    g_state->runtime.SetCustomEmitters(std::move(emitters));
    g_state->runtime.SetTables({}, {}, std::move(zones));
    g_state->hasActiveEffects.store(anyFx || g_state->runtime.HasActiveEffects(),
                                    std::memory_order_release);
}

} // namespace

extern "C" void RTFX_Init(rtfx_point_in_solid_fn solid, rtfx_cluster_at_fn cluster)
{
    if (g_state)
    {
        return;
    }
    g_state = new State();
    g_state->solid = solid;
    g_state->cluster = cluster;
    qray::fx::HostCallbacks cb;
    cb.pointInSolid = PointInSolidMeters;
    cb.clusterAt = ClusterAtMeters;
    g_state->runtime.SetHostCallbacks(cb);
}

extern "C" void RTFX_Shutdown(void)
{
    delete g_state;
    g_state = nullptr;
}

extern "C" void RTFX_ClearLevel(void)
{
    Guard guard;
    if (!g_state)
    {
        return;
    }
    g_state->effects.clear();
    g_state->runtime.Reset();
    g_state->runtime.SetCustomEmitters({});
    g_state->runtime.SetTables({}, {}, {});
    g_state->hasActiveEffects.store(false, std::memory_order_release);
}

extern "C" int RTFX_LoadLevelLightsYaml(const char *text, size_t length, const char *level)
{
    Guard guard;
    if (!g_state || !text || length == 0 || !level || !level[0])
    {
        return 0;
    }
    std::vector<qray::fx::LevelEffect> parsed;
    bool hasBlock = false;
    qray::fx::ParseLevelEffectsYaml(std::string_view(text, length), level, parsed, &hasBlock);
    if (!hasBlock)
    {
        return 0;
    }
    g_state->effects = std::move(parsed);
    g_state->runtime.Reset();
    RebuildRuntimeFromEffectsLocked();
    return 1;
}

extern "C" void RTFX_RefreshClusters(void)
{
    Guard guard;
    RebuildRuntimeFromEffectsLocked();
}

extern "C" void RTFX_Reset(void)
{
    Guard guard;
    if (!g_state)
    {
        return;
    }
    g_state->runtime.Reset();
    RebuildRuntimeFromEffectsLocked();
}

extern "C" int RTFX_ShouldHide(const char *asset, uint64_t instanceId, const float origin[3],
                                int *keepLight)
{
    if (!g_state || !origin)
    {
        return 0;
    }
    float m[3];
    ToMeters(origin, m);
    bool keep = false;
    const bool hide = g_state->runtime.ShouldHide(asset, instanceId, m, &keep);
    if (keepLight)
    {
        *keepLight = keep ? 1 : 0;
    }
    return hide ? 1 : 0;
}

extern "C" int RTFX_NeedsObservation(const char *asset, uint64_t instanceId, const float origin[3])
{
    if (!g_state || !origin)
    {
        return 0;
    }
    float m[3];
    ToMeters(origin, m);
    return (g_state->runtime.HasRuleFor(asset, m) ||
            g_state->runtime.ShouldHide(asset, instanceId, m, nullptr))
               ? 1
               : 0;
}

extern "C" int RTFX_HasActiveEffects(void)
{
    return (g_state && g_state->hasActiveEffects.load(std::memory_order_acquire)) ? 1 : 0;
}

extern "C" int RTFX_ObserveClassicParticle(double simTime, const float origin[3])
{
    Guard guard;
    if (!g_state || !origin)
    {
        return 0;
    }
    float m[3];
    ToMeters(origin, m);
    return g_state->runtime.ObserveClassicParticle(simTime, m) ? 1 : 0;
}

extern "C" void RTFX_Frame(QrInstance instance, double simTime, float dt, int frozen,
                           const float camOrigin[3], const rtfx_observation_t *obs, size_t count)
{
    Guard guard;
    if (!g_state || !instance)
    {
        return;
    }
    std::vector<qray::fx::Observation> &list = g_state->scratch;
    list.clear();
    list.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        const rtfx_observation_t &o = obs[i];
        qray::fx::Observation m;
        m.asset = o.asset;
        m.instanceId = o.instance_id;
        ToMeters(o.origin, m.origin);
        ToMeters(o.prev_origin, m.prevOrigin);
        m.prevDt = o.prev_dt;
        std::memcpy(m.forward, o.forward, sizeof(m.forward));
        std::memcpy(m.wallNormal, o.wall_normal, sizeof(m.wallNormal));
        m.radius = o.radius * kU2M;
        m.alpha = o.alpha;
        m.frame = o.frame;
        m.cluster = o.cluster;
        m.isStatic = o.is_static != 0;
        list.push_back(m);
    }

    float cam[3] = {};
    if (camOrigin)
    {
        ToMeters(camOrigin, cam);
    }
    g_state->runtime.Step(simTime, dt, frozen != 0, cam, list.data(), list.size());

    const bool activeNow = g_state->runtime.HasActiveEffects();
    g_state->hasActiveEffects.store(activeNow, std::memory_order_release);
    if (!activeNow && g_state->gpuCleared)
    {
        return;
    }

    g_state->runtime.Submit(instance);
    for (const QrParticleBurstInfo &b : g_state->runtime.TakeBursts())
    {
        qrSpawnParticleBurst(instance, &b);
    }
    g_state->gpuCleared = !activeNow;
}

extern "C" void RTFX_ClearGpu(QrInstance instance)
{
    Guard guard;
    if (!instance || (g_state && g_state->gpuCleared))
    {
        return;
    }
    qrUploadParticleEmitters(instance, 0u, nullptr);
    qrSetVectorFieldVolumes(instance, 0u, nullptr);
    if (g_state)
    {
        g_state->gpuCleared = true;
    }
}

extern "C" uint32_t RTFX_CollectDistortions(QrDistortionPrimitive *out, uint32_t maxCount,
                                            uint32_t seedBase, int includeSpriteEmitters)
{
    Guard guard;
    if (!g_state || !out || maxCount == 0u)
    {
        return 0u;
    }
    uint32_t written = 0u;
    uint32_t seed = seedBase;
    for (const qray::fx::LevelEffect &fx : g_state->effects)
    {
        if (written >= maxCount)
        {
            break;
        }
        if (fx.shape == qray::fx::LevelEffectShape::SpriteEmitter && !includeSpriteEmitters)
        {
            continue;
        }
        if (!qray::fx::LevelEffectHasDistortion(fx))
        {
            continue;
        }
        QrDistortionPrimitive prim = qray::fx::MakeDistortionPrimitiveMeters(fx, seed++);
        prim.position.data[0] *= kM2U;
        prim.position.data[1] *= kM2U;
        prim.position.data[2] *= kM2U;
        prim.radius *= kM2U;
        prim.height *= kM2U;
        out[written++] = prim;
    }
    return written;
}

extern "C" size_t RTFX_Sites(rtfx_site_t *out, size_t maxCount)
{
    Guard guard;
    if (!g_state || !out)
    {
        return 0;
    }
    size_t n = 0;
    for (const qray::fx::Site &s : g_state->runtime.Sites())
    {
        if (n >= maxCount)
        {
            break;
        }
        rtfx_site_t &d = out[n++];
        d.kind = static_cast<int>(s.kind);
        d.id = s.id;
        std::snprintf(d.asset, sizeof(d.asset), "%s", s.asset.c_str());
        d.origin[0] = s.origin.x * kM2U;
        d.origin[1] = s.origin.y * kM2U;
        d.origin[2] = s.origin.z * kM2U;
        d.direction[0] = s.direction.x;
        d.direction[1] = s.direction.y;
        d.direction[2] = s.direction.z;
        d.active = s.active ? 1 : 0;
        d.hidden = s.hidden ? 1 : 0;
    }
    return n;
}

extern "C" size_t RTFX_LivePuffs(void)
{
    return g_state ? g_state->runtime.LivePuffs() : 0;
}
