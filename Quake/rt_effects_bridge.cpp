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

#include <qray/entity_effects.h>
#include <qray/level_effects.h>

#include "qr_spatial_adapter.h"

// qr_spatial_adapter.h redirects the qr* names of host files to the unit-converting
// wrappers. The runtime already works in meters, so it must call the SDK itself.
#undef qrUploadRasterizedGeometry
#undef qrUploadParticleEmitters
#undef qrSetVectorFieldVolumes
#undef qrSpawnParticleBurst
#undef qrUploadSphericalLight
#undef qrUploadSpotLight

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace
{

constexpr float kU2M = QR_QUAKE_UNIT_IN_METERS;
constexpr float kM2U = 1.0f / QR_QUAKE_UNIT_IN_METERS;

struct State
{
    qray::fx::Runtime                           runtime;
    qray::fx::EntityEffectsRuntime              entityRuntime;
    qray::fx::EntityEffectsDocument             entityBaseDoc;
    std::vector<qray::fx::LevelEffect>          effects;
    std::atomic<bool>                           hasActiveEffects{false};
    std::atomic<bool>                           hasActiveEntityEffects{false};
    std::atomic<bool>                           hasWatchPaths{false};
    rtfx_point_in_solid_fn                      solid = nullptr;
    rtfx_cluster_at_fn                          cluster = nullptr;
    bool                                        gpuCleared = true;
    std::recursive_mutex                        lock;
    std::vector<qray::fx::Observation>          scratch;
    std::vector<qray::fx::EntityObservation>    entityScratch;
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

void UpdateActiveAtomicsLocked()
{
    if (!g_state)
    {
        return;
    }
    const bool entityActive = g_state->entityRuntime.HasActiveEffects();
    g_state->hasActiveEntityEffects.store(entityActive, std::memory_order_release);
    g_state->hasActiveEffects.store(g_state->runtime.HasActiveEffects() || entityActive,
                                    std::memory_order_release);
}

void BuildBasisFromNormal(const float nIn[3], float outFwd[3], float outLeft[3], float outUp[3])
{
    const float len = std::sqrt(nIn[0] * nIn[0] + nIn[1] * nIn[1] + nIn[2] * nIn[2]);
    const float nx = len > 1e-5f ? nIn[0] / len : 0.0f;
    const float ny = len > 1e-5f ? nIn[1] / len : 0.0f;
    const float nz = len > 1e-5f ? nIn[2] / len : 1.0f;
    const float hx = std::fabs(nz) < 0.9f ? 0.0f : 1.0f;
    const float hy = 0.0f;
    const float hz = std::fabs(nz) < 0.9f ? 1.0f : 0.0f;
    float lx = ny * hz - nz * hy;
    float ly = nz * hx - nx * hz;
    float lz = nx * hy - ny * hx;
    const float llen = std::sqrt(lx * lx + ly * ly + lz * lz);
    if (llen > 1e-5f)
    {
        lx /= llen;
        ly /= llen;
        lz /= llen;
    }
    else
    {
        lx = 0.0f;
        ly = 1.0f;
        lz = 0.0f;
    }
    outUp[0] = nx;
    outUp[1] = ny;
    outUp[2] = nz;
    outLeft[0] = lx;
    outLeft[1] = ly;
    outLeft[2] = lz;
    outFwd[0] = ly * nz - lz * ny;
    outFwd[1] = lz * nx - lx * nz;
    outFwd[2] = lx * ny - ly * nx;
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
    const bool entityActive = g_state->entityRuntime.HasActiveEffects();
    g_state->hasActiveEntityEffects.store(entityActive, std::memory_order_release);
    g_state->hasActiveEffects.store(anyFx || g_state->runtime.HasActiveEffects() || entityActive,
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
    qray::fx::EntityEffectHostCallbacks ecb;
    ecb.pointInSolid = PointInSolidMeters;
    ecb.clusterAt = ClusterAtMeters;
    g_state->entityRuntime.SetHostCallbacks(ecb);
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
    UpdateActiveAtomicsLocked();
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
    g_state->entityRuntime.Reset();
    RebuildRuntimeFromEffectsLocked();
}

extern "C" void RTFX_ClearEntityEffects(void)
{
    Guard guard;
    if (!g_state)
    {
        return;
    }
    g_state->entityBaseDoc = {};
    g_state->entityRuntime.Reset();
    g_state->entityRuntime.SetWatchPaths({});
    g_state->entityRuntime.SetBaseDocument({});
    g_state->entityRuntime.SetDocument({});
    g_state->hasWatchPaths.store(false, std::memory_order_release);
    UpdateActiveAtomicsLocked();
}

extern "C" int RTFX_AddEntityEffectsBaseYaml(const char *text, size_t length)
{
    Guard guard;
    if (!g_state || !text || length == 0u)
    {
        return 0;
    }
    qray::fx::EntityEffectsDocument parsed;
    if (!qray::fx::ParseEntityEffectsYaml(std::string_view(text, length), parsed))
    {
        return 0;
    }
    if (g_state->entityBaseDoc.bindings.empty())
    {
        g_state->entityBaseDoc = std::move(parsed);
    }
    else
    {
        g_state->entityBaseDoc =
            qray::fx::MergeEntityEffectsDocuments(g_state->entityBaseDoc, parsed);
    }
    g_state->entityRuntime.SetBaseDocument(g_state->entityBaseDoc);
    UpdateActiveAtomicsLocked();
    return 1;
}

extern "C" void RTFX_SetEntityEffectsWatchPaths(const char *const *paths, size_t count)
{
    Guard guard;
    if (!g_state)
    {
        return;
    }
    std::vector<std::string> list;
    list.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        if (paths && paths[i] && paths[i][0] != '\0')
        {
            list.emplace_back(paths[i]);
        }
    }
    g_state->hasWatchPaths.store(!list.empty(), std::memory_order_release);
    g_state->entityRuntime.SetWatchPaths(std::move(list));
    g_state->entityRuntime.ReloadNow(nullptr);
    UpdateActiveAtomicsLocked();
}

extern "C" size_t RTFX_ReloadEntityEffects(void)
{
    Guard guard;
    if (!g_state)
    {
        return 0u;
    }
    g_state->entityRuntime.ReloadNow(nullptr);
    UpdateActiveAtomicsLocked();
    return g_state->entityRuntime.Document().bindings.size();
}

extern "C" int RTFX_PollEntityEffectsHotReload(double simTime)
{
    Guard guard;
    if (!g_state || !g_state->hasWatchPaths.load(std::memory_order_acquire))
    {
        return 0;
    }
    if (!g_state->entityRuntime.PollHotReload(simTime, 0.25f, nullptr))
    {
        return 0;
    }
    UpdateActiveAtomicsLocked();
    return 1;
}

extern "C" int RTFX_HasActiveEntityEffects(void)
{
    return (g_state && g_state->hasActiveEntityEffects.load(std::memory_order_acquire)) ? 1 : 0;
}

extern "C" int RTFX_HasEntityWatchPaths(void)
{
    return (g_state && g_state->hasWatchPaths.load(std::memory_order_acquire)) ? 1 : 0;
}

extern "C" int RTFX_ShouldHideEntity(const char *classname, const char *model, int *keepLight)
{
    if (keepLight)
    {
        *keepLight = 0;
    }
    if (!g_state)
    {
        return 0;
    }
    bool keep = false;
    const bool hide =
        g_state->entityRuntime.ShouldHideOriginal(classname, model, nullptr, nullptr, &keep);
    if (keepLight)
    {
        *keepLight = keep ? 1 : 0;
    }
    return hide ? 1 : 0;
}

extern "C" int RTFX_NeedsEntityObservation(const char *classname, const char *model)
{
    if (!g_state)
    {
        return 0;
    }
    return (g_state->entityRuntime.HasBindingFor(qray::fx::EffectBindingSection::EntityFx,
                                                 classname, model, nullptr) ||
            g_state->entityRuntime.ShouldHideOriginal(classname, model, nullptr, nullptr, nullptr))
               ? 1
               : 0;
}

extern "C" void RTFX_TriggerEvent(double simTime, const rtfx_event_trigger_t *trigger)
{
    Guard guard;
    if (!g_state || !trigger)
    {
        return;
    }
    qray::fx::EventTrigger trig = {};
    trig.eventName = trigger->event_name;
    trig.classname = trigger->classname;
    trig.model = trigger->model;
    ToMeters(trigger->origin, trig.origin);
    trig.scale = trigger->scale > 0.0f ? trigger->scale : 1.0f;
    trig.cluster = trigger->cluster;
    const float nLen =
        std::fabs(trigger->normal[0]) + std::fabs(trigger->normal[1]) + std::fabs(trigger->normal[2]);
    const float dLen = std::fabs(trigger->direction[0]) + std::fabs(trigger->direction[1]) +
                       std::fabs(trigger->direction[2]);
    const float *axis = nLen > 1e-4f ? trigger->normal : (dLen > 1e-4f ? trigger->direction : nullptr);
    const float fallbackUp[3] = { 0.0f, 0.0f, 1.0f };
    const float *src = axis ? axis : fallbackUp;
    std::memcpy(trig.direction, src, sizeof(trig.direction));
    std::memcpy(trig.normal, src, sizeof(trig.normal));
    BuildBasisFromNormal(src, trig.forward, trig.left, trig.up);
    trig.transformValid = true;
    g_state->entityRuntime.TriggerEvent(simTime, trig);
    UpdateActiveAtomicsLocked();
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

extern "C" void RTFX_FrameEx(QrInstance instance, const rtfx_frame_desc_t *desc)
{
    Guard guard;
    if (!g_state || !instance || !desc)
    {
        return;
    }
    const double simTime = desc->sim_time;
    const float dt = desc->dt;
    const int frozen = desc->frozen;
    const float *camOrigin = desc->cam_origin;
    const rtfx_observation_t *obs = desc->obs;
    const size_t count = desc->count;
    const rtfx_entity_observation_t *entityObs = desc->entity_obs;
    const size_t entityCount = desc->entity_count;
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

    std::vector<qray::fx::EntityObservation> &elist = g_state->entityScratch;
    elist.clear();
    elist.reserve(entityCount);
    for (size_t i = 0; i < entityCount; ++i)
    {
        const rtfx_entity_observation_t &o = entityObs[i];
        qray::fx::EntityObservation m = {};
        m.instanceId = o.instance_id;
        m.classname = o.classname;
        m.model = o.model;
        ToMeters(o.origin, m.origin);
        ToMeters(o.prev_origin, m.prevOrigin);
        ToMeters(o.velocity, m.velocity);
        std::memcpy(m.forward, o.forward, sizeof(m.forward));
        std::memcpy(m.left, o.left, sizeof(m.left));
        std::memcpy(m.up, o.up, sizeof(m.up));
        std::memcpy(m.surfaceNormal, o.surface_normal, sizeof(m.surfaceNormal));
        m.radius = o.radius * kU2M;
        m.prevDt = o.prev_dt;
        m.cluster = o.cluster;
        m.hasPrevOrigin = o.has_prev_origin != 0;
        m.transformValid = o.transform_valid != 0;
        m.isStatic = o.is_static != 0;
        elist.push_back(m);
    }

    float cam[3] = {};
    if (camOrigin)
    {
        ToMeters(camOrigin, cam);
    }
    g_state->runtime.Step(simTime, dt, frozen != 0, cam, list.data(), list.size());
    g_state->entityRuntime.Step(simTime, dt, frozen != 0, cam, elist.data(), elist.size());

    const bool entityActive = g_state->entityRuntime.HasActiveEffects();
    const bool activeNow = g_state->runtime.HasActiveEffects() || entityActive;
    g_state->hasActiveEntityEffects.store(entityActive, std::memory_order_release);
    g_state->hasActiveEffects.store(activeNow, std::memory_order_release);
    if (!activeNow && g_state->gpuCleared)
    {
        return;
    }

    g_state->runtime.SubmitSmoke(instance);
    g_state->entityRuntime.SubmitSmoke(instance);
    g_state->entityRuntime.SubmitLights(instance);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    g_state->runtime.CollectGpu(emitters, fields); // clears both vectors first
    g_state->entityRuntime.CollectGpuEmitters(emitters, fields, qray::fx::kMaxGpuEmitters);
    qrUploadParticleEmitters(instance, static_cast<uint32_t>(emitters.size()),
                             emitters.empty() ? nullptr : emitters.data());
    qrSetVectorFieldVolumes(instance, static_cast<uint32_t>(fields.size()),
                            fields.empty() ? nullptr : fields.data());

    for (const QrParticleBurstInfo &b : g_state->runtime.TakeBursts())
    {
        qrSpawnParticleBurst(instance, &b);
    }
    std::vector<QrParticleBurstInfo> entBursts;
    g_state->entityRuntime.TakeBursts(entBursts);
    for (const QrParticleBurstInfo &b : entBursts)
    {
        qrSpawnParticleBurst(instance, &b);
    }
    g_state->gpuCleared = !activeNow;
}

extern "C" void RTFX_Frame(QrInstance instance, double simTime, float dt, int frozen,
                           const float camOrigin[3], const rtfx_observation_t *obs, size_t count)
{
    rtfx_frame_desc_t desc = {};
    desc.sim_time = simTime;
    desc.dt = dt;
    desc.frozen = frozen;
    desc.cam_origin = camOrigin;
    desc.obs = obs;
    desc.count = count;
    RTFX_FrameEx(instance, &desc);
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
    if (written < maxCount)
    {
        std::vector<QrDistortionPrimitive> entDist;
        g_state->entityRuntime.CollectDistortions(entDist, maxCount - written);
        for (QrDistortionPrimitive prim : entDist)
        {
            if (written >= maxCount)
            {
                break;
            }
            prim.position.data[0] *= kM2U;
            prim.position.data[1] *= kM2U;
            prim.position.data[2] *= kM2U;
            prim.radius *= kM2U;
            prim.height *= kM2U;
            out[written++] = prim;
        }
    }
    return written;
}

extern "C" void RTFX_EntityStats(size_t *outBindings, size_t *outEmitters, size_t *outPuffs,
                                 size_t *outDistortions, size_t *outLights)
{
    Guard guard;
    if (!g_state)
    {
        if (outBindings) *outBindings = 0u;
        if (outEmitters) *outEmitters = 0u;
        if (outPuffs) *outPuffs = 0u;
        if (outDistortions) *outDistortions = 0u;
        if (outLights) *outLights = 0u;
        return;
    }
    if (outBindings) *outBindings = g_state->entityRuntime.Document().bindings.size();
    if (outEmitters) *outEmitters = g_state->entityRuntime.ActiveEmitters();
    if (outPuffs) *outPuffs = g_state->entityRuntime.LivePuffs();
    if (outDistortions) *outDistortions = g_state->entityRuntime.ActiveDistortions();
    if (outLights) *outLights = g_state->entityRuntime.ActiveLights();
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
