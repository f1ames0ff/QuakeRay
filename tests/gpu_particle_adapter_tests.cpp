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

#include <qray/qray.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace
{

int g_failures = 0;
int g_checks = 0;

QrParticleBurstInfo g_lastBurst = {};
uint32_t g_burstCalls = 0u;
QrDecalUploadInfo g_lastDecal = {};
uint32_t g_decalCalls = 0u;
std::vector<QrParticleEmitterInfo> g_lastEmitters;
std::vector<QrVectorFieldVolume> g_lastVolumes;

void Check (bool condition, const char *label)
{
    g_checks++;
    if (!condition)
    {
        g_failures++;
        std::printf("FAIL: %s\n", label);
    }
}

bool Near (float a, float b, float eps = 1e-5f)
{
    return std::fabs(a - b) <= eps;
}

} // namespace

extern "C"
{

QrResult QRCONV qrUploadGeometry (QrInstance, const QrGeometryUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrUpdateGeometryTransform (QrInstance, const QrUpdateTransformInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadRasterizedGeometry (QrInstance, const QrRasterizedGeometryUploadInfo *,
                                            const float *, const QrViewport *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadParticles (QrInstance, const QrParticleUploadInfo *) { return QR_SUCCESS; }

QrResult QRCONV qrSpawnParticleBurst (QrInstance, const QrParticleBurstInfo *pBurstInfo)
{
    g_burstCalls++;
    if (pBurstInfo != nullptr)
    {
        g_lastBurst = *pBurstInfo;
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadParticleEmitters (QrInstance, uint32_t count, const QrParticleEmitterInfo *pEmitters)
{
    if (pEmitters != nullptr && count > 0u)
    {
        g_lastEmitters.assign(pEmitters, pEmitters + count);
    }
    else
    {
        g_lastEmitters.clear();
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrSetVectorFieldVolumes (QrInstance, uint32_t count, const QrVectorFieldVolume *pVolumes)
{
    if (pVolumes != nullptr && count > 0u)
    {
        g_lastVolumes.assign(pVolumes, pVolumes + count);
    }
    else
    {
        g_lastVolumes.clear();
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadDecal (QrInstance, const QrDecalUploadInfo *pUploadInfo)
{
    g_decalCalls++;
    if (pUploadInfo != nullptr)
    {
        g_lastDecal = *pUploadInfo;
    }
    return QR_SUCCESS;
}
QrResult QRCONV qrUploadPortal (QrInstance, const QrPortalUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadSphericalLight (QrInstance, const QrSphericalLightUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadSpotLight (QrInstance, const QrSpotLightUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadPolygonalLight (QrInstance, const QrPolygonalLightUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadTexturedAreaLight (QrInstance, const QrTexturedAreaLightUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadTexturedAreaLights (QrInstance, const QrTexturedAreaLightUploadInfo *, uint32_t) { return QR_SUCCESS; }
QrResult QRCONV qrUploadDtalGroups (QrInstance, const QrDtalGroupUploadBatch *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadClusterLightSources (QrInstance, const QrClusterLightSourcesUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrBeginClusterLightSources (QrInstance, const QrClusterLightSourcesUploadInfo *, uint32_t) { return QR_SUCCESS; }
QrResult QRCONV qrSetLightGridReachOverrides (QrInstance, const uint64_t *, const float *, uint32_t) { return QR_SUCCESS; }
QrResult QRCONV qrUploadWorldLights (QrInstance, const QrWorldLightsUploadInfo *) { return QR_SUCCESS; }
QrResult QRCONV qrSetFogVolumes (QrInstance, uint32_t, const QrFogVolume *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadDistortions (QrInstance, uint32_t, const QrDistortionPrimitive *) { return QR_SUCCESS; }
QrResult QRCONV qrDrawFrame (QrInstance, const QrDrawFrameInfo *) { return QR_SUCCESS; }

} // extern "C"

#include "qr_spatial_adapter.h"
#include "r_gpu_part.h"

namespace
{

void TestParticleBurstAdapter ()
{
    QrParticleBurstInfo burst = {};
    burst.origin = {{ 80.0f, -40.0f, 120.0f }};
    burst.direction = {{ 0.0f, 0.0f, 1.0f }};
    burst.coneHalfAngleRadians = 0.75f;
    burst.count = 32u;
    burst.originJitterRadius = 4.0f;
    burst.speedMin = 80.0f;
    burst.speedMax = 240.0f;
    burst.sizeStartMin = 2.0f;
    burst.sizeStartMax = 4.0f;
    burst.sizeEndScale = 0.25f;
    burst.velocityStretch = 0.035f;
    burst.lifetimeMin = 1.0f;
    burst.lifetimeMax = 2.0f;
    burst.emission = 18.0f;
    burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
    burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;

    g_burstCalls = 0u;
    Check(qrSpawnParticleBurst(nullptr, &burst) == QR_SUCCESS, "qrSpawnParticleBurst returns QR_SUCCESS");
    Check(g_burstCalls == 1u, "qrSpawnParticleBurst forwards once");
    Check(Near(g_lastBurst.origin.data[0], 2.0f) &&
              Near(g_lastBurst.origin.data[1], -1.0f) &&
              Near(g_lastBurst.origin.data[2], 3.0f),
          "burst origin converts 40 Quake units per meter");
    Check(Near(g_lastBurst.originJitterRadius, 0.1f), "originJitterRadius scales to meters");
    Check(Near(g_lastBurst.speedMin, 2.0f) && Near(g_lastBurst.speedMax, 6.0f),
          "burst speed scales to meters/sec");
    Check(Near(g_lastBurst.sizeStartMin, 0.05f) && Near(g_lastBurst.sizeStartMax, 0.10f),
          "burst size scales to meters");
    Check(Near(g_lastBurst.sizeEndScale, 0.25f) && Near(g_lastBurst.emission, 18.0f),
          "dimensionless sizeEndScale and emission stay invariant");

    QrParticleEmitterInfo emitter = {};
    emitter.uniqueID = 42ull;
    emitter.spawnRate = 25.0f;
    emitter.burst = burst;
    Check(qrUploadParticleEmitters(nullptr, 1u, &emitter) == QR_SUCCESS, "qrUploadParticleEmitters succeeds");
    Check(g_lastEmitters.size() == 1u, "emitter list forwarded");
    Check(Near(g_lastEmitters[0].burst.origin.data[0], 2.0f) &&
              Near(g_lastEmitters[0].burst.speedMax, 6.0f),
          "emitter burst spatial fields convert to meters");

    QrParticleBurstInfo liquidBurst = burst;
    liquidBurst.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
    liquidBurst.sizeEndScale = 0.90f;
    Check(qrSpawnParticleBurst(nullptr, &liquidBurst) == QR_SUCCESS, "liquid burst forwards cleanly");
    Check(g_lastBurst.renderMode == QR_GPU_PARTICLE_RENDER_LIQUID, "liquid renderMode preserved");
}

void TestVectorFieldAdapter ()
{
    QrVectorFieldVolume vol = {};
    vol.kind = QR_VECTOR_FIELD_KIND_CURL_NOISE;
    vol.worldFromLocal.matrix[0][0] = 80.0f;
    vol.worldFromLocal.matrix[1][1] = 40.0f;
    vol.worldFromLocal.matrix[2][2] = 120.0f;
    vol.worldFromLocal.matrix[0][3] = 400.0f;
    vol.worldFromLocal.matrix[1][3] = -200.0f;
    vol.worldFromLocal.matrix[2][3] = 80.0f;
    vol.intensity = 160.0f;
    vol.maxSpeed = 320.0f;
    vol.curlFrequency = 0.025f;
    vol.curlScrollSpeed = 40.0f;

    Check(qrSetVectorFieldVolumes(nullptr, 1u, &vol) == QR_SUCCESS, "qrSetVectorFieldVolumes succeeds");
    Check(g_lastVolumes.size() == 1u, "vector field volume forwarded");
    Check(Near(g_lastVolumes[0].worldFromLocal.matrix[0][0], 2.0f) &&
              Near(g_lastVolumes[0].worldFromLocal.matrix[1][1], 1.0f) &&
              Near(g_lastVolumes[0].worldFromLocal.matrix[2][2], 3.0f),
          "vector field box extents scale to meters");
    Check(Near(g_lastVolumes[0].worldFromLocal.matrix[0][3], 10.0f) &&
              Near(g_lastVolumes[0].worldFromLocal.matrix[1][3], -5.0f) &&
              Near(g_lastVolumes[0].worldFromLocal.matrix[2][3], 2.0f),
          "vector field box center scales to meters");
    Check(Near(g_lastVolumes[0].intensity, 4.0f) && Near(g_lastVolumes[0].maxSpeed, 8.0f),
          "vector field speeds scale to m/s");
    Check(Near(g_lastVolumes[0].curlFrequency, 1.0f) && Near(g_lastVolumes[0].curlScrollSpeed, 1.0f),
          "vector field spatial frequency multiplies by 40 units/m");
}

void TestBloodClassification ()
{
    Check(R_GpuParticles_IsBloodColor(73, 20) == 1, "SpawnBlood palette 73 classified as blood");
    Check(R_GpuParticles_IsBloodColor(67, 12) == 1, "Gib blood palette 67 classified as blood");
    Check(R_GpuParticles_IsBloodColor(225, 16) == 1, "Lightning blood palette 225 classified as blood");
    Check(R_GpuParticles_IsBloodColor(0, 20) == 0, "Shotgun chip color 0 is not blood");
    Check(R_GpuParticles_IsBloodColor(226, 20) == 0, "Knightspike color 226 is not blood");
    Check(R_GpuParticles_IsBloodColor(75, 1024) == 0, "Explosion count 1024 overrides blood color");
}

void TestDecalAdapter ()
{
    QrDecalUploadInfo decal = {};
    decal.transform.matrix[0][0] = 0.25f;
    decal.transform.matrix[1][1] = 0.25f;
    decal.transform.matrix[2][2] = 0.05f;
    decal.transform.matrix[0][3] = 400.0f;
    decal.transform.matrix[1][3] = -200.0f;
    decal.transform.matrix[2][3] = 80.0f;
    decal.material = 42u;
    decal.opacity = 0.65f;
    decal.emissiveHeat = 0.85f;

    g_decalCalls = 0u;
    Check(qrUploadDecal(nullptr, &decal) == QR_SUCCESS, "qrUploadDecal succeeds");
    Check(g_decalCalls == 1u, "qrUploadDecal forwarded once");
    Check(Near(g_lastDecal.transform.matrix[0][0], 0.25f) &&
              Near(g_lastDecal.transform.matrix[1][1], 0.25f) &&
              Near(g_lastDecal.transform.matrix[2][2], 0.05f),
          "decal basis columns preserved in meters");
    Check(Near(g_lastDecal.transform.matrix[0][3], 10.0f) &&
              Near(g_lastDecal.transform.matrix[1][3], -5.0f) &&
              Near(g_lastDecal.transform.matrix[2][3], 2.0f),
          "decal translation scales from Quake units to meters");
    Check(g_lastDecal.material == 42u && Near(g_lastDecal.opacity, 0.65f) &&
              Near(g_lastDecal.emissiveHeat, 0.85f),
          "decal material, opacity and emissiveHeat preserved");
}

} // namespace

int main ()
{
    TestParticleBurstAdapter();
    TestVectorFieldAdapter();
    TestBloodClassification();
    TestDecalAdapter();

    if (g_failures != 0)
    {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }

    std::printf("%d checks passed\n", g_checks);
    return 0;
}
