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

namespace
{

int g_failures = 0;
int g_checks = 0;
int g_smokeUploads = 0;
uint32_t g_lastEmitterCount = 0;
uint32_t g_lastFieldCount = 0;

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

QrResult QRCONV qrUploadParticleEmitters(QrInstance, uint32_t count, const QrParticleEmitterInfo *)
{
    g_lastEmitterCount = count;
    return QR_SUCCESS;
}

QrResult QRCONV qrSetVectorFieldVolumes(QrInstance, uint32_t count, const QrVectorFieldVolume *)
{
    g_lastFieldCount = count;
    return QR_SUCCESS;
}

QrResult QRCONV qrSpawnParticleBurst(QrInstance, const QrParticleBurstInfo *)
{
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

} // namespace

int main()
{
    TestBridgeYamlAndSuppressionTrajectory();

    if (g_failures != 0)
    {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("%d checks passed\n", g_checks);
    return 0;
}
