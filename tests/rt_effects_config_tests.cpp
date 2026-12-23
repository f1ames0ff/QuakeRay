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

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <vector>

namespace
{

int g_failures = 0;
int g_checks = 0;
int g_smokeUploads = 0;
int g_burstUploads = 0;
uint32_t g_lastEmitterCount = 0;
uint32_t g_lastFieldCount = 0;
std::vector<uint64_t> g_lastEmitterIds;
std::vector<uint64_t> g_lastLightIds;

void Check(bool condition, const char *label)
{
    ++g_checks;
    if (!condition)
    {
        ++g_failures;
        std::printf("FAIL: %s\n", label);
    }
}

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

} // namespace

// Lightweight SDK API stubs so the host bridge links standalone without Vulkan.
extern "C" {

QrResult QRCONV qrUploadRasterizedGeometry(QrInstance, const QrRasterizedGeometryUploadInfo *,
                                           const float *, const QrViewport *)
{
    ++g_smokeUploads;
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadParticleEmitters(QrInstance, uint32_t count,
                                         const QrParticleEmitterInfo *emitters)
{
    g_lastEmitterCount = count;
    g_lastEmitterIds.clear();
    if (emitters != nullptr)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            g_lastEmitterIds.push_back(emitters[i].uniqueID);
        }
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrSetVectorFieldVolumes(QrInstance, uint32_t count, const QrVectorFieldVolume *)
{
    g_lastFieldCount = count;
    return QR_SUCCESS;
}

QrResult QRCONV qrSpawnParticleBurst(QrInstance, const QrParticleBurstInfo *)
{
    ++g_burstUploads;
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadSphericalLight(QrInstance, const QrSphericalLightUploadInfo *info)
{
    if (info != nullptr)
    {
        g_lastLightIds.push_back(info->uniqueID);
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadSpotLight(QrInstance, const QrSpotLightUploadInfo *info)
{
    if (info != nullptr)
    {
        g_lastLightIds.push_back(info->uniqueID);
    }
    return QR_SUCCESS;
}

} // extern "C"

namespace
{

const char *kLightsYaml =
    "ad_swamp:\n"
    "  effects:\n"
    "    - shape: heat_box\n"
    "      name: swamp_lava\n"
    "      origin: 80 0 -64\n"
    "      size: 4 2 2.2\n"
    "      strength: 0.7\n"
    "    - shape: sprite_emitter\n"
    "      name: boiler_steam\n"
    "      origin: 400 80 120\n"
    "      direction: 1 0 0\n"
    "      preset: steam_jet\n"
    "      hide_sprites: true\n"
    "      suppress_radius: 1.5\n"
    "      sprite_filter: s_steam.spr\n"
    "      keep_sprite_light: false\n"
    "      heat_haze: true\n"
    "      radius: 0.6\n"
    "      height: 1.8\n"
    "      strength: 0.5\n"
    "      gpu_enabled: true\n"
    "      gpu_spawn_rate: 25\n"
    "      gpu_curl: true\n";

void TestBridgeYamlAndSuppressionTrajectory()
{
    RTFX_Init(nullptr, nullptr);
    RTFX_ClearLevel();

    Check(RTFX_LoadLevelLightsYaml(kLightsYaml, std::strlen(kLightsYaml), "other_map") == 0,
          "unmatched level returns 0");
    Check(RTFX_LoadLevelLightsYaml(kLightsYaml, std::strlen(kLightsYaml), "ad_swamp") == 1,
          "matching level loads effects block from qray.lights.yaml");
    Check(RTFX_HasActiveEffects() == 1, "active SpriteEmitter marks RTFX_HasActiveEffects");

    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    const float pNear[3] = { 420.0f, 80.0f, 120.0f };   // 20u = 0.5m from origin (<= 1.5m)
    const float pMid[3] = { 475.0f, 80.0f, 120.0f };    // 75u = 1.875m (> 1.5m, step <= 80u)
    const float pFar[3] = { 540.0f, 80.0f, 120.0f };    // 140u = 3.5m
    const QrInstance dummyQr = reinterpret_cast<QrInstance>(static_cast<uintptr_t>(1));

    int keepLight = 1;
    Check(RTFX_ShouldHide("progs/s_steam.spr", 501u, pNear, &keepLight) == 1 && keepLight == 0,
          "sprite inside Quake-unit suppress_radius is hidden with keep_sprite_light=0");
    Check(RTFX_ShouldHide("progs/s_bullet.spr", 502u, pNear, &keepLight) == 0,
          "non-matching sprite filter is not hidden");
    Check(RTFX_NeedsObservation("progs/s_steam.spr", 501u, pNear) == 1,
          "sprite inside zone needs observation for birth tracking");

    rtfx_observation_t obs = {};
    obs.asset = "progs/s_steam.spr";
    obs.instance_id = 501u;
    std::memcpy(obs.origin, pNear, sizeof(pNear));
    std::memcpy(obs.prev_origin, pNear, sizeof(pNear));
    obs.alpha = 1.0f;

    RTFX_Frame(dummyQr, 1.0, 0.05f, 0, cam, &obs, 1);
    Check(g_lastEmitterCount == 1u && g_lastFieldCount == 1u,
          "SpriteEmitter uploads GPU emitter and curl vector field");

    keepLight = 1;
    Check(RTFX_ShouldHide("progs/s_steam.spr", 501u, pMid, &keepLight) == 1 && keepLight == 0,
          "born-hidden puff exiting Quake-unit radius remains suppressed");
    std::memcpy(obs.prev_origin, pNear, sizeof(pNear));
    std::memcpy(obs.origin, pMid, sizeof(pMid));
    obs.prev_dt = 0.05f;
    RTFX_Frame(dummyQr, 1.05, 0.05f, 0, cam, &obs, 1);

    Check(RTFX_ShouldHide("progs/s_steam.spr", 501u, pFar, &keepLight) == 1 && keepLight == 0,
          "born-hidden puff stays suppressed across continued flight");

    // Distortion scaling check (pos/radius/height * 40, HeatBox axis stays in meters)
    QrDistortionPrimitive dist[8] = {};
    const uint32_t dNoSprite = RTFX_CollectDistortions(dist, 8u, 10u, 0);
    Check(dNoSprite == 1u && dist[0].type == QR_DISTORTION_TYPE_HEAT_BOX &&
              Near(dist[0].position.data[0], 80.0f) && Near(dist[0].axis.data[0], 2.0f) &&
              Near(dist[0].axis.data[2], 1.1f),
          "HeatBox distortion keeps axis in meters while position scales to Quake units");

    const uint32_t dAll = RTFX_CollectDistortions(dist, 8u, 10u, 1);
    Check(dAll == 2u && dist[1].type == QR_DISTORTION_TYPE_HEAT_HAZE &&
              Near(dist[1].position.data[0], 400.0f) && Near(dist[1].radius, 24.0f) &&
              Near(dist[1].height, 72.0f),
          "SpriteEmitter heat_haze scales position, radius (0.6m->24u), and height (1.8m->72u)");

    RTFX_ClearLevel();
    Check(RTFX_ShouldHide("progs/s_steam.spr", 501u, pNear, &keepLight) == 0 &&
              RTFX_HasActiveEffects() == 0,
          "RTFX_ClearLevel clears effects and suppression state");
    RTFX_Shutdown();
}

void TestEntityEffectsBridge()
{
    const char *kBaseYaml =
        "version: 1\n"
        "entity_fx:\n"
        "  - name: base_torch\n"
        "    match_type: classname\n"
        "    match: light_torch_small_walltorch\n"
        "    hide_original: true\n"
        "    keep_original_light: true\n"
        "    slots:\n"
        "      - name: embers\n"
        "        type: gpu_particles\n"
        "        trigger: continuous\n"
        "        gpu_spawn_rate: 12\n"
        "      - name: smoke\n"
        "        type: volumetric_smoke\n"
        "        trigger: continuous\n"
        "        smoke_spawn_rate: 12\n"
        "      - name: haze\n"
        "        type: distortion\n"
        "        trigger: continuous\n"
        "        distortion_type: heat_haze\n"
        "        radius: 0.25\n"
        "        height: 0.75\n"
        "      - name: glow\n"
        "        type: light_flash\n"
        "        trigger: continuous\n"
        "        light_intensity: 3.5\n"
        "event_bindings:\n"
        "  - name: rocket_impact_fx\n"
        "    match_type: event\n"
        "    match: rocket_explosion\n"
        "    slots:\n"
        "      - name: blast_burst\n"
        "        type: gpu_particles\n"
        "        trigger: on_impact\n"
        "        burst_count: 16\n"
        "      - name: blast_flash\n"
        "        type: light_flash\n"
        "        trigger: on_impact\n"
        "        duration: 0.3\n"
        "        light_intensity: 8.0\n";

    const std::filesystem::path tmpYaml =
        std::filesystem::temp_directory_path() / "vkquake_rt_entity_fx_bridge_test.yaml";
    std::error_code ec;
    std::filesystem::remove(tmpYaml, ec);

    RTFX_Init(nullptr, nullptr);
    RTFX_ClearLevel();
    RTFX_ClearEntityEffects();
    Check(RTFX_AddEntityEffectsBaseYaml(kBaseYaml, std::strlen(kBaseYaml)) == 1,
          "RTFX_AddEntityEffectsBaseYaml loads base YAML");
    const std::string watchPathStr = tmpYaml.string();
    const char *watchPath = watchPathStr.c_str();
    RTFX_SetEntityEffectsWatchPaths(&watchPath, 1u);
    Check(RTFX_HasActiveEntityEffects() == 1 && RTFX_HasEntityWatchPaths() == 1,
          "base entity FX active with watch path configured");

    int keepLight = 0;
    Check(RTFX_ShouldHideEntity("light_torch_small_walltorch", "progs/flame.mdl", &keepLight) == 1 &&
              keepLight == 1,
          "RTFX_ShouldHideEntity reports hide=1 and keep_light=1");
    Check(RTFX_NeedsEntityObservation("light_torch_small_walltorch", "progs/flame.mdl") == 1,
          "RTFX_NeedsEntityObservation matches wall torch");

    // Non-destructive merge: also load a level sprite emitter from qray.lights.yaml.
    Check(RTFX_LoadLevelLightsYaml(kLightsYaml, std::strlen(kLightsYaml), "ad_swamp") == 1,
          "load level sprite effects alongside entity effects");

    const QrInstance dummyQr = reinterpret_cast<QrInstance>(static_cast<uintptr_t>(1));
    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    rtfx_observation_t spriteObs = {};
    spriteObs.asset = "progs/s_steam.spr";
    spriteObs.instance_id = 700u;
    spriteObs.origin[0] = 420.0f;
    spriteObs.origin[1] = 80.0f;
    spriteObs.origin[2] = 120.0f;
    std::memcpy(spriteObs.prev_origin, spriteObs.origin, sizeof(spriteObs.origin));
    spriteObs.alpha = 1.0f;

    rtfx_entity_observation_t torches[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        torches[i].classname = "light_torch_small_walltorch";
        torches[i].model = "progs/flame.mdl";
        torches[i].instance_id = uint64_t(10) + static_cast<uint64_t>(i);
        torches[i].origin[0] = float(i + 1) * 160.0f;
        torches[i].origin[1] = 40.0f;
        torches[i].origin[2] = 80.0f;
        std::memcpy(torches[i].prev_origin, torches[i].origin, sizeof(torches[i].origin));
        torches[i].forward[0] = 1.0f;
        torches[i].left[1] = 1.0f;
        torches[i].up[2] = 1.0f;
        torches[i].surface_normal[2] = 1.0f;
        torches[i].radius = 12.0f;
        torches[i].transform_valid = 1;
        torches[i].is_static = 1;
    }

    g_smokeUploads = 0;
    g_lastEmitterCount = 0;
    g_lastEmitterIds.clear();
    g_lastLightIds.clear();

    rtfx_frame_desc_t frameDesc = {};
    frameDesc.sim_time = 1.0;
    frameDesc.dt = 0.05f;
    frameDesc.frozen = 0;
    frameDesc.cam_origin = cam;
    frameDesc.obs = &spriteObs;
    frameDesc.count = 1u;
    frameDesc.entity_obs = torches;
    frameDesc.entity_count = 3u;
    RTFX_FrameEx(dummyQr, &frameDesc);
    Check(g_smokeUploads > 0, "RTFX_FrameEx uploads volumetric smoke puffs");
    Check(g_lastEmitterCount == 4u,
          "non-destructive merge keeps 1 level sprite emitter + 3 entity torch emitters");

    std::set<uint64_t> entityEmitterIds;
    for (uint64_t id : g_lastEmitterIds)
    {
        if (id >= 0x6900000000000000ull)
        {
            entityEmitterIds.insert(id);
        }
    }
    Check(entityEmitterIds.size() == 3u,
          "3 wall torches emit 3 distinct entity GPU emitter uniqueIDs");

    std::set<uint64_t> torchLightIds(g_lastLightIds.begin(), g_lastLightIds.end());
    Check(g_lastLightIds.size() == 3u && torchLightIds.size() == 3u &&
              *torchLightIds.begin() >= 0x6800000000000000ull,
          "3 wall torches emit 3 distinct light uniqueIDs in reserved range");

    QrDistortionPrimitive dist[8] = {};
    const uint32_t dCount = RTFX_CollectDistortions(dist, 8u, 10u, 0);
    Check(dCount == 4u, "collects 1 HeatBox + 3 entity torch heat_haze distortions");
    Check(Near(dist[1].position.data[0], 160.0f) && Near(dist[1].radius, 10.0f) &&
              Near(dist[1].height, 30.0f) && Near(dist[1].axis.data[0], 1.0f),
          "entity heat_haze scales pos/radius/height to Quake units and keeps unit axis");

    std::filesystem::remove(tmpYaml, ec);
    RTFX_ClearEntityEffects();
    RTFX_ClearLevel();
    RTFX_Shutdown();
}

void TestEntityEffectsHotReloadAndEvents()
{
    const char *kBaseYaml =
        "version: 1\n"
        "entity_fx:\n"
        "  - name: base_torch\n"
        "    match_type: classname\n"
        "    match: light_torch_small_walltorch\n"
        "    hide_original: true\n"
        "    keep_original_light: true\n"
        "    slots:\n"
        "      - name: embers\n"
        "        type: gpu_particles\n"
        "        trigger: continuous\n"
        "        gpu_spawn_rate: 12\n"
        "event_bindings:\n"
        "  - name: rocket_impact_fx\n"
        "    match_type: event\n"
        "    match: rocket_explosion\n"
        "    slots:\n"
        "      - name: blast_burst\n"
        "        type: gpu_particles\n"
        "        trigger: on_impact\n"
        "        burst_count: 16\n"
        "      - name: blast_flash\n"
        "        type: light_flash\n"
        "        trigger: on_impact\n"
        "        duration: 0.3\n"
        "        light_intensity: 8.0\n";

    const std::filesystem::path tmpYaml =
        std::filesystem::temp_directory_path() / "vkquake_rt_entity_fx_hotreload_test.yaml";
    std::error_code ec;
    std::filesystem::remove(tmpYaml, ec);

    RTFX_Init(nullptr, nullptr);
    RTFX_ClearLevel();
    RTFX_ClearEntityEffects();
    RTFX_AddEntityEffectsBaseYaml(kBaseYaml, std::strlen(kBaseYaml));
    const std::string watchPathStr = tmpYaml.string();
    const char *watchPath = watchPathStr.c_str();
    RTFX_SetEntityEffectsWatchPaths(&watchPath, 1u);

    // Hot-reload override check.
    {
        std::ofstream f(tmpYaml, std::ios::binary | std::ios::trunc);
        f << "version: 1\n"
             "entity_fx:\n"
             "  - name: override_torch\n"
             "    match_type: classname\n"
             "    match: light_torch_small_walltorch\n"
             "    hide_original: false\n"
             "    slots:\n"
             "      - name: embers\n"
             "        type: gpu_particles\n"
             "        trigger: continuous\n"
             "        gpu_spawn_rate: 8\n";
    }
    int keepLight = 0;
    Check(RTFX_PollEntityEffectsHotReload(2.0) == 1, "hot reload detects new loose override file");
    Check(RTFX_ShouldHideEntity("light_torch_small_walltorch", "progs/flame.mdl", &keepLight) == 0,
          "hot-reloaded override updates hide_original to false");

    // Event trigger check.
    const QrInstance dummyQr = reinterpret_cast<QrInstance>(static_cast<uintptr_t>(1));
    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    rtfx_event_trigger_t trig = {};
    trig.event_name = "rocket_explosion";
    trig.origin[0] = 200.0f;
    trig.normal[2] = 1.0f;
    trig.scale = 1.0f;
    g_burstUploads = 0;
    g_lastLightIds.clear();
    RTFX_TriggerEvent(2.05, &trig);
    rtfx_frame_desc_t frameDesc = {};
    frameDesc.sim_time = 2.05;
    frameDesc.dt = 0.05f;
    frameDesc.cam_origin = cam;
    RTFX_FrameEx(dummyQr, &frameDesc);
    Check(g_burstUploads >= 1 && !g_lastLightIds.empty(),
          "RTFX_TriggerEvent emits event_bindings burst and flash");

    std::filesystem::remove(tmpYaml, ec);
    RTFX_ClearEntityEffects();
    RTFX_ClearLevel();
    RTFX_Shutdown();
}

} // namespace

int main()
{
    TestBridgeYamlAndSuppressionTrajectory();
    TestEntityEffectsBridge();
    TestEntityEffectsHotReloadAndEvents();

    if (g_failures != 0)
    {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("%d checks passed\n", g_checks);
    return 0;
}
