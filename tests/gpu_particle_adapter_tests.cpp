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

#include <chrono>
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
QrLiquidSplashInfo g_lastSplash = {};
uint32_t g_splashCalls = 0u;
QrSurfaceStainInfo g_lastStain = {};
uint32_t g_stainCalls = 0u;
QrGeometryUploadInfo g_lastGeom = {};
uint32_t g_geomCalls = 0u;
QrDecalUploadInfo g_lastDecal = {};
uint32_t g_decalCalls = 0u;
std::vector<QrParticleEmitterInfo> g_lastEmitters;
std::vector<QrVectorFieldVolume> g_lastVolumes;
std::vector<QrMediumVolume> g_lastMedia;
std::vector<QrMediumVolume> g_lastMediumVolumes;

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

QrResult QRCONV qrUploadGeometry (QrInstance, const QrGeometryUploadInfo *pInfo)
{
    g_geomCalls++;
    if (pInfo != nullptr)
    {
        g_lastGeom = *pInfo;
    }
    return QR_SUCCESS;
}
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

QrResult QRCONV qrSpawnLiquidSplash (QrInstance, const QrLiquidSplashInfo *pSplashInfo)
{
    g_splashCalls++;
    if (pSplashInfo != nullptr)
    {
        g_lastSplash = *pSplashInfo;
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrStampSurfaceStain (QrInstance, const QrSurfaceStainInfo *pStainInfo)
{
    g_stainCalls++;
    if (pStainInfo != nullptr)
    {
        g_lastStain = *pStainInfo;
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

QrResult QRCONV qrSetMediumVolumes (QrInstance, uint32_t count, const QrMediumVolume *pVolumes)
{
    if (pVolumes != nullptr && count > 0u)
    {
        g_lastMedia.assign(pVolumes, pVolumes + count);
        g_lastMediumVolumes.assign(pVolumes, pVolumes + count);
    }
    else
    {
        g_lastMedia.clear();
        g_lastMediumVolumes.clear();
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
QrResult QRCONV qrSetLightGridReachOverrides (QrInstance, const uint64_t *, const float *, uint32_t) { return QR_SUCCESS; }
QrResult QRCONV qrSetFogVolumes (QrInstance, uint32_t, const QrFogVolume *) { return QR_SUCCESS; }
QrResult QRCONV qrUploadDistortions (QrInstance, uint32_t, const QrDistortionPrimitive *) { return QR_SUCCESS; }
QrResult QRCONV qrDrawFrame (QrInstance, const QrDrawFrameInfo *) { return QR_SUCCESS; }

} // extern "C"

#include "qr_spatial_adapter.h"
#include "r_gpu_part.h"
#include "r_map_media.h"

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
    burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
                  QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    burst.spawnBoxHalfExtents = {{ 40.0f, 80.0f, 20.0f }};
    burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
    burst.stain.radius = 20.0f;
    burst.stain.opacity = 0.55f;
    burst.stain.wetness = 0.85f;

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
    Check(Near(g_lastBurst.spawnBoxHalfExtents.data[0], 1.0f) &&
              Near(g_lastBurst.spawnBoxHalfExtents.data[1], 2.0f) &&
              Near(g_lastBurst.spawnBoxHalfExtents.data[2], 0.5f),
          "burst spawnBoxHalfExtents scales to meters");
    Check((g_lastBurst.flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) != 0u &&
              g_lastBurst.stain.kind == QR_SURFACE_STAIN_BLOOD &&
              Near(g_lastBurst.stain.radius, 0.5f) &&
              Near(g_lastBurst.stain.opacity, 0.55f) &&
              Near(g_lastBurst.stain.wetness, 0.85f),
          "burst stain parameters convert radius to meters and preserve metadata");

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
    liquidBurst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                        QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT |
                        QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    liquidBurst.stain.radius = 8.0f;
    liquidBurst.sizeEndScale = 0.90f;
    Check(qrSpawnParticleBurst(nullptr, &liquidBurst) == QR_SUCCESS, "liquid burst forwards cleanly");
    Check(g_lastBurst.renderMode == QR_GPU_PARTICLE_RENDER_LIQUID &&
              (g_lastBurst.flags & (QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT |
                                    QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT)) ==
                  (QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT |
                   QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) &&
              Near(g_lastBurst.stain.radius, 0.2f),
          "liquid renderMode, shatter+stain flags, and stain.radius preserved");
}

void TestSurfaceStainAdapter ()
{
    QrSurfaceStainInfo stain = {};
    stain.position = {{ 80.0f, -40.0f, 120.0f }};
    stain.normal = {{ 0.0f, 0.0f, 1.0f }};
    stain.velocity = {{ 40.0f, 0.0f, -80.0f }};
    stain.radius = 12.0f;
    stain.color = {{ 0.045f, 0.0015f, 0.0012f }};
    stain.opacity = 0.6f;
    stain.wetness = 0.9f;
    stain.heat = 0.0f;
    stain.kind = QR_SURFACE_STAIN_BLOOD;
    stain.seed = 123u;

    g_stainCalls = 0u;
    Check(qrStampSurfaceStain(nullptr, &stain) == QR_SUCCESS, "qrStampSurfaceStain returns QR_SUCCESS");
    Check(g_stainCalls == 1u, "qrStampSurfaceStain forwards once");
    Check(Near(g_lastStain.position.data[0], 2.0f) &&
              Near(g_lastStain.position.data[1], -1.0f) &&
              Near(g_lastStain.position.data[2], 3.0f),
          "stain position converts to meters");
    Check(Near(g_lastStain.velocity.data[0], 1.0f) &&
              Near(g_lastStain.velocity.data[1], 0.0f) &&
              Near(g_lastStain.velocity.data[2], -2.0f),
          "stain velocity converts to m/s");
    Check(Near(g_lastStain.radius, 0.3f), "stain radius scales to meters");
    Check(Near(g_lastStain.normal.data[2], 1.0f) &&
              Near(g_lastStain.opacity, 0.6f) &&
              Near(g_lastStain.wetness, 0.9f) &&
              g_lastStain.kind == QR_SURFACE_STAIN_BLOOD &&
              g_lastStain.seed == 123u,
          "stain dimensionless metadata preserved");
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
              Near(g_lastDecal.emissiveHeat, 0.85f) && g_lastDecal.flags == 0u,
          "decal material, opacity, emissiveHeat, and default flags==0 preserved");

    QrDecalUploadInfo dynDecal = decal;
    dynDecal.material = 77u;
    dynDecal.emissiveHeat = 0.0f;
    dynDecal.flags = QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT;
    g_decalCalls = 0u;
    Check(qrUploadDecal(nullptr, &dynDecal) == QR_SUCCESS && g_decalCalls == 1u &&
              g_lastDecal.material == 77u && g_lastDecal.flags == QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT,
          "dynamic-only blood nail decal flag QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT forwarded intact");
}

void TestMediumVolumesAdapter ()
{
    QrMediumVolume vol = {};
    vol.kind = QR_PARTICLE_MEDIUM_WATER;
    vol.priority = 10;
    vol.worldFromLocal.matrix[0][0] = 80.0f;
    vol.worldFromLocal.matrix[1][1] = 40.0f;
    vol.worldFromLocal.matrix[2][2] = 120.0f;
    vol.worldFromLocal.matrix[0][3] = 400.0f;
    vol.worldFromLocal.matrix[1][3] = -200.0f;
    vol.worldFromLocal.matrix[2][3] = 80.0f;
    vol.flowVelocity = {{ 40.0f, -80.0f, 20.0f }};
    vol.turbulenceStrength = 160.0f;
    vol.turbulenceFrequency = 0.025f;
    vol.flags = QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;

    Check(qrSetMediumVolumes(nullptr, 1u, &vol) == QR_SUCCESS, "qrSetMediumVolumes succeeds");
    Check(g_lastMediumVolumes.size() == 1u, "medium volume forwarded");
    Check(Near(g_lastMediumVolumes[0].worldFromLocal.matrix[0][0], 2.0f) &&
              Near(g_lastMediumVolumes[0].worldFromLocal.matrix[1][1], 1.0f) &&
              Near(g_lastMediumVolumes[0].worldFromLocal.matrix[2][2], 3.0f),
          "medium box extents scale to meters");
    Check(Near(g_lastMediumVolumes[0].worldFromLocal.matrix[0][3], 10.0f) &&
              Near(g_lastMediumVolumes[0].worldFromLocal.matrix[1][3], -5.0f) &&
              Near(g_lastMediumVolumes[0].worldFromLocal.matrix[2][3], 2.0f),
          "medium box center scales to meters");
    Check(Near(g_lastMediumVolumes[0].flowVelocity.data[0], 1.0f) &&
              Near(g_lastMediumVolumes[0].flowVelocity.data[1], -2.0f) &&
              Near(g_lastMediumVolumes[0].flowVelocity.data[2], 0.5f),
          "medium flowVelocity scales to m/s");
    Check(Near(g_lastMediumVolumes[0].turbulenceStrength, 4.0f) &&
              Near(g_lastMediumVolumes[0].turbulenceFrequency, 1.0f),
          "medium turbulence parameters convert to SI meters");
    Check(g_lastMediumVolumes[0].kind == QR_PARTICLE_MEDIUM_WATER &&
              g_lastMediumVolumes[0].priority == 10 &&
              g_lastMediumVolumes[0].flags == QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT &&
              Near(g_lastMediumVolumes[0].density, 0.0f) &&
              Near(g_lastMediumVolumes[0].viscosity, 0.0f),
          "medium kind, priority, flags, and zero scalar defaults preserved");

    Check(qrSetMediumVolumes(nullptr, 0u, nullptr) == QR_SUCCESS && g_lastMediumVolumes.empty(),
          "qrSetMediumVolumes(0, nullptr) clears medium volumes");
}

void TestGeometryStainObjectIdAdapter ()
{
    QrVertex vert = {};
    vert.position[0] = 40.0f;
    uint32_t indices[3] = { 0u, 0u, 0u };

    QrGeometryUploadInfo info = {};
    info.uniqueID = 99ull;
    info.flags = QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT;
    info.geomType = QR_GEOMETRY_TYPE_STATIC_MOVABLE;
    info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    info.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    info.vertexCount = 1u;
    info.pVertices = &vert;
    info.indexCount = 3u;
    info.pIndices = indices;
    info.transform.matrix[0][0] = info.transform.matrix[1][1] = info.transform.matrix[2][2] = 1.0f;
    info.transform.matrix[0][3] = 80.0f;
    info.stainObjectId = 42u;

    g_geomCalls = 0u;
    g_lastGeom = {};
    Check(qrUploadGeometry(nullptr, &info) == QR_SUCCESS, "qrUploadGeometry succeeds");
    Check(g_geomCalls == 1u &&
              g_lastGeom.geomType == QR_GEOMETRY_TYPE_STATIC_MOVABLE &&
              g_lastGeom.flags == QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT &&
              g_lastGeom.stainObjectId == 42u &&
              Near(g_lastGeom.transform.matrix[0][3], 2.0f),
          "qrUploadGeometry preserves stainObjectId, flags, and geomType while converting transform to meters");
}

bool BoxContainsPoint (const r_map_media_box_t &b, float x, float y, float z)
{
    return x >= b.min[0] && x <= b.max[0] &&
           y >= b.min[1] && y <= b.max[1] &&
           z >= b.min[2] && z <= b.max[2];
}

bool AnyBoxContainsPoint (const r_map_media_box_t *boxes, size_t count, float x, float y, float z)
{
    for (size_t i = 0u; i < count; i++)
    {
        if (BoxContainsPoint(boxes[i], x, y, z))
        {
            return true;
        }
    }
    return false;
}

void TestMapMediaCorruptLeafBoundsAndNonAxial ()
{
    // Reproduces E3M1 Leaf 103: non-axial slime corner with massively inflated stored leaf->minmaxs.
    const float kInvSqrt2 = 0.70710678f;
    const r_map_media_plane_t planes[6] = {
        { { 1.0f, 0.0f, 0.0f }, 1809.5f, 0 },
        { { 0.0f, 0.0f, 1.0f }, -192.0f, 2 },
        { { 0.0f, 0.0f, 1.0f }, -368.0f, 2 },
        { { 1.0f, 0.0f, 0.0f }, 1864.0f, 0 },
        { { 0.0f, 1.0f, 0.0f }, -512.0f, 1 },
        { { kInvSqrt2, kInvSqrt2, 0.0f }, kInvSqrt2 * (1809.5f - 850.0f), 3 },
    };
    const r_map_media_node_t nodes[6] = {
        { 0, 0, { 1, ~1 }, { -1000.0f, -1600.0f, -512.0f, 2000.0f, 1200.0f, 256.0f } },
        { 0, 1, { ~1, 2 }, {} },
        { 0, 2, { 3, ~0 }, {} },
        { 0, 3, { ~0, 4 }, {} },
        { 0, 4, { ~1, 5 }, {} },
        { 0, 5, { ~2, ~0 }, {} },
    };
    const r_map_media_leaf_t leafs[3] = {
        { R_MAP_MEDIA_CONTENTS_SOLID, {}, 0 },
        { R_MAP_MEDIA_CONTENTS_EMPTY, {}, 0 },
        { R_MAP_MEDIA_CONTENTS_SLIME, { -752.0f, -1408.0f, -368.0f, 1864.0f, 1120.0f, -192.0f }, 0 },
    };
    const r_map_media_bsp_t bsp = { planes, 6u, nodes, 6u, leafs, 3u };

    r_map_media_box_t out[64] = {};
    const size_t n = R_MapMedia_BuildBoxes(&bsp, out, 64u);
    Check(n >= 1u, "E3M1 non-axial slime corner emits at least one safe medium box");
    for (size_t i = 0u; i < n; i++)
    {
        Check(out[i].kind == QR_PARTICLE_MEDIUM_SLIME, "slime leaf preserves QR_PARTICLE_MEDIUM_SLIME");
    }
    Check(!AnyBoxContainsPoint(out, n, 617.8f, 330.6f, -192.0f),
          "corrupt leaf minmaxs must not leak slime to no_blood_1 floor");
    Check(!AnyBoxContainsPoint(out, n, 617.8f, 330.6f, -195.2f),
          "corrupt leaf minmaxs must not leak slime 3.2qu below no_blood_1 floor");
    Check(!AnyBoxContainsPoint(out, n, -510.9f, -418.2f, -288.0f),
          "corrupt leaf minmaxs must not leak slime to no_blood_2 floor");
    Check(AnyBoxContainsPoint(out, n, 1840.0f, -700.0f, -280.0f),
          "true slime interior point remains inside emitted medium box");
}

void TestMapMediaDiagonalWaterAirFree ()
{
    const float kInvSqrt2 = 0.70710678f;
    const r_map_media_plane_t planes[1] = {
        { { kInvSqrt2, kInvSqrt2, 0.0f }, 0.0f, 3 },
    };
    const r_map_media_node_t nodes[1] = {
        { 0, 0, { ~1, ~2 }, { -256.0f, -256.0f, -128.0f, 256.0f, 256.0f, 128.0f } },
    };
    const r_map_media_leaf_t leafs[3] = {
        { R_MAP_MEDIA_CONTENTS_SOLID, {}, 0 },
        { R_MAP_MEDIA_CONTENTS_WATER, { -256.0f, -256.0f, -128.0f, 256.0f, 256.0f, 128.0f }, 0 },
        { R_MAP_MEDIA_CONTENTS_EMPTY, {}, 0 },
    };
    const r_map_media_bsp_t bsp = { planes, 1u, nodes, 1u, leafs, 3u };

    r_map_media_box_t out[128] = {};
    const size_t n = R_MapMedia_BuildBoxes(&bsp, out, 128u);
    Check(n >= 1u, "diagonal water leaf subdivides into safe boxes");

    bool anyAirLeak = false;
    for (size_t i = 0u; i < n; i++)
    {
        if ((out[i].min[0] + 1.0f) + (out[i].min[1] + 1.0f) <= -1.0f)
        {
            anyAirLeak = true;
        }
    }
    Check(!anyAirLeak, "subdivided diagonal water boxes never overlap CONTENTS_EMPTY");
    Check(AnyBoxContainsPoint(out, n, 128.0f, 128.0f, 0.0f) &&
              AnyBoxContainsPoint(out, n, 200.0f, 0.0f, 0.0f),
          "interior water points stay covered after diagonal subdivision");
}

void TestMapMediaSkipsTeleOnlyWater ()
{
    const r_map_media_plane_t planes[1] = {
        { { 1.0f, 0.0f, 0.0f }, 0.0f, 0 },
    };
    const r_map_media_node_t nodes[1] = {
        { 0, 0, { ~1, ~2 }, { -128.0f, -128.0f, -128.0f, 128.0f, 128.0f, 128.0f } },
    };
    const r_map_media_leaf_t leafs[3] = {
        { R_MAP_MEDIA_CONTENTS_SOLID, {}, 0 },
        { R_MAP_MEDIA_CONTENTS_WATER, { 0.0f, -128.0f, -128.0f, 128.0f, 128.0f, 128.0f }, 1 },
        { R_MAP_MEDIA_CONTENTS_EMPTY, {}, 0 },
    };
    const r_map_media_bsp_t bsp = { planes, 1u, nodes, 1u, leafs, 3u };

    r_map_media_box_t out[16] = {};
    Check(R_MapMedia_BuildBoxes(&bsp, out, 16u) == 0u,
          "teleporter-only CONTENTS_WATER leaf emits zero liquid volumes");
}

void TestMapMediaSafeCompactionOverCap ()
{
    // 6 separate water pockets [100*i, 100*i + 40] divided by CONTENTS_EMPTY gaps [100*i + 40, 100*(i+1)].
    std::vector<r_map_media_plane_t> planes;
    std::vector<r_map_media_node_t> nodes;
    std::vector<r_map_media_leaf_t> leafs;
    leafs.push_back({ R_MAP_MEDIA_CONTENTS_SOLID, {}, 0 });
    leafs.push_back({ R_MAP_MEDIA_CONTENTS_EMPTY, {}, 0 });

    for (int i = 0; i < 6; i++)
    {
        const float xStart = float(i) * 100.0f;
        const float xEnd = xStart + 40.0f + float(i); // slightly different volumes
        planes.push_back({ { 1.0f, 0.0f, 0.0f }, xStart, 0 });
        planes.push_back({ { 1.0f, 0.0f, 0.0f }, xEnd, 0 });
        const int waterLeafIdx = int(leafs.size());
        leafs.push_back({ R_MAP_MEDIA_CONTENTS_WATER, {}, 0 });

        const int nodeStartIdx = int(nodes.size());
        const int nodeEndIdx = nodeStartIdx + 1;
        const int nextNodeOrEmpty = (i == 5) ? ~1 : (nodeStartIdx + 2);
        nodes.push_back({ 0, int(planes.size()) - 2, { nodeEndIdx, ~1 }, {} });
        nodes.push_back({ 0, int(planes.size()) - 1, { nextNodeOrEmpty, ~waterLeafIdx }, {} });
    }
    nodes[0].minmaxs[0] = -64.0f;
    nodes[0].minmaxs[1] = -64.0f;
    nodes[0].minmaxs[2] = -64.0f;
    nodes[0].minmaxs[3] = 700.0f;
    nodes[0].minmaxs[4] = 64.0f;
    nodes[0].minmaxs[5] = 64.0f;

    const r_map_media_bsp_t bsp = {
        planes.data(), planes.size(),
        nodes.data(), nodes.size(),
        leafs.data(), leafs.size(),
    };

    r_map_media_box_t out[4] = {};
    const size_t n = R_MapMedia_BuildBoxes(&bsp, out, 4u);
    Check(n <= 4u && n > 0u, "compaction enforces maxOutBoxes cap");
    bool crossedGap = false;
    for (int i = 0; i < 5; i++)
    {
        if (AnyBoxContainsPoint(out, n, float(i) * 100.0f + 70.0f, 0.0f, 0.0f))
        {
            crossedGap = true;
        }
    }
    Check(!crossedGap, "compaction over cap never merges water boxes across CONTENTS_EMPTY gaps");
}

int BuildPocketRangeBspNode (int lo, int hi, int emptyLeafIdx,
                             std::vector<r_map_media_plane_t> &planes,
                             std::vector<r_map_media_node_t> &nodes,
                             std::vector<r_map_media_leaf_t> &leafs)
{
    if (lo + 1 == hi)
    {
        const float xStart = float(lo) * 100.0f;
        const float xEnd = xStart + 40.0f + float(lo % 16);
        const int p0 = int(planes.size());
        planes.push_back({ { 1.0f, 0.0f, 0.0f }, xStart, 0 });
        planes.push_back({ { 1.0f, 0.0f, 0.0f }, xEnd, 0 });

        const int waterLeafIdx = int(leafs.size());
        leafs.push_back({
            R_MAP_MEDIA_CONTENTS_WATER,
            { xStart, -64.0f, -64.0f, xEnd, 64.0f, 64.0f },
            0,
        });

        const int nodeEndIdx = int(nodes.size());
        nodes.push_back({ 0, p0 + 1, { ~emptyLeafIdx, ~waterLeafIdx }, {} });
        const int nodeStartIdx = int(nodes.size());
        nodes.push_back({ 0, p0, { nodeEndIdx, ~emptyLeafIdx }, {} });
        return nodeStartIdx;
    }

    const int mid = lo + (hi - lo) / 2;
    const float splitX = float(mid) * 100.0f - 10.0f;
    const int pSplit = int(planes.size());
    planes.push_back({ { 1.0f, 0.0f, 0.0f }, splitX, 0 });

    const int rightChild = BuildPocketRangeBspNode(mid, hi, emptyLeafIdx, planes, nodes, leafs);
    const int leftChild = BuildPocketRangeBspNode(lo, mid, emptyLeafIdx, planes, nodes, leafs);
    const int nodeIdx = int(nodes.size());
    nodes.push_back({ 0, pSplit, { rightChild, leftChild }, {} });
    return nodeIdx;
}

void TestMapMediaLargeMapCompactionFast ()
{
    constexpr int kPockets = 2048;
    std::vector<r_map_media_plane_t> planes;
    std::vector<r_map_media_node_t> nodes;
    std::vector<r_map_media_leaf_t> leafs;
    planes.reserve(kPockets * 3 + 4);
    nodes.reserve(kPockets * 3 + 4);
    leafs.reserve(kPockets + 4);

    leafs.push_back({ R_MAP_MEDIA_CONTENTS_SOLID, {}, 0 });
    leafs.push_back({ R_MAP_MEDIA_CONTENTS_EMPTY, {}, 0 });

    // Root slot 0 must hold the tree root so R_MapMedia_BuildBoxes starts traversal at node 0.
    nodes.push_back({});
    const int builtRoot = BuildPocketRangeBspNode(0, kPockets, 1, planes, nodes, leafs);
    nodes[0] = nodes[builtRoot];
    nodes[0].minmaxs[0] = -64.0f;
    nodes[0].minmaxs[1] = -64.0f;
    nodes[0].minmaxs[2] = -64.0f;
    nodes[0].minmaxs[3] = float(kPockets) * 100.0f + 64.0f;
    nodes[0].minmaxs[4] = 64.0f;
    nodes[0].minmaxs[5] = 64.0f;

    const r_map_media_bsp_t bsp = {
        planes.data(), planes.size(),
        nodes.data(), nodes.size(),
        leafs.data(), leafs.size(),
    };

    std::vector<r_map_media_box_t> out(256u);
    const auto t0 = std::chrono::steady_clock::now();
    const size_t n = R_MapMedia_BuildBoxes(&bsp, out.data(), out.size());
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

    Check(n == 256u, "2048-pocket compaction reaches 256-box cap");
    bool crossedGap = false;
    for (int i = 0; i < kPockets - 1; i++)
    {
        if (AnyBoxContainsPoint(out.data(), n, float(i) * 100.0f + 70.0f, 0.0f, 0.0f))
        {
            crossedGap = true;
            break;
        }
    }
    Check(!crossedGap, "2048-pocket compaction never merges across CONTENTS_EMPTY air gaps");
    Check(elapsedMs < 500, "2048-pocket compaction finishes in under 500 ms");
    std::printf("  TestMapMediaLargeMapCompactionFast: %zu boxes in %lld ms\n", n, (long long)elapsedMs);
}

void TestMediumVolumeAdapter ()
{
    std::vector<QrMediumVolume> media(2u);
    media[0] = {};
    media[0].kind = QR_PARTICLE_MEDIUM_WATER;
    media[0].priority = 10;
    media[0].worldFromLocal.matrix[0][0] = 160.0f;
    media[0].worldFromLocal.matrix[1][1] = 80.0f;
    media[0].worldFromLocal.matrix[2][2] = 40.0f;
    media[0].worldFromLocal.matrix[0][3] = 400.0f;
    media[0].worldFromLocal.matrix[1][3] = -120.0f;
    media[0].worldFromLocal.matrix[2][3] = -40.0f;
    media[0].flowVelocity = {{ 80.0f, -40.0f, 0.0f }};
    media[0].turbulenceStrength = 120.0f;
    media[0].turbulenceFrequency = 0.05f;
    media[0].flags = QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;

    media[1] = media[0];
    media[1].kind = QR_PARTICLE_MEDIUM_LAVA;
    media[1].turbulenceStrength = 0.0f;
    media[1].turbulenceFrequency = -1.0f;

    Check(qrSetMediumVolumes(nullptr, static_cast<uint32_t>(media.size()), media.data()) == QR_SUCCESS,
          "qrSetMediumVolumes succeeds");
    Check(g_lastMedia.size() == 2u, "medium volumes forwarded");
    Check(Near(g_lastMedia[0].worldFromLocal.matrix[0][0], 4.0f) &&
              Near(g_lastMedia[0].worldFromLocal.matrix[1][1], 2.0f) &&
              Near(g_lastMedia[0].worldFromLocal.matrix[2][2], 1.0f) &&
              Near(g_lastMedia[0].worldFromLocal.matrix[0][3], 10.0f) &&
              Near(g_lastMedia[0].worldFromLocal.matrix[1][3], -3.0f) &&
              Near(g_lastMedia[0].worldFromLocal.matrix[2][3], -1.0f),
          "medium volume bounds convert to meters");
    Check(Near(g_lastMedia[0].flowVelocity.data[0], 2.0f) &&
              Near(g_lastMedia[0].flowVelocity.data[1], -1.0f) &&
              Near(g_lastMedia[0].turbulenceStrength, 3.0f) &&
              Near(g_lastMedia[0].turbulenceFrequency, 2.0f),
          "medium flow/turbulence convert to metric units and 1/m");
    Check(Near(g_lastMedia[1].turbulenceStrength, 0.0f) &&
              Near(g_lastMedia[1].turbulenceFrequency, -1.0f),
          "medium <= 0 sentinel values stay invariant");
}

void TestLiquidSplashAdapter ()
{
    QrLiquidSplashInfo splash = {};
    splash.medium = QR_PARTICLE_MEDIUM_SLIME;
    splash.origin = {{ 200.0f, -80.0f, 40.0f }};
    splash.normal = {{ 0.0f, 0.0f, 1.0f }};
    splash.velocity = {{ 160.0f, 0.0f, -240.0f }};
    splash.cluster = 77u;
    splash.sizeScale = 1.35f;
    splash.impactEnergy = 1.6f;
    splash.emissionScale = 2.0f;
    splash.useCustomColor = QR_TRUE;
    splash.customColor = {{ 0.25f, 0.45f, 0.05f }};
    splash.flags = QR_LIQUID_SPLASH_SCREEN_DROPS_BIT;

    g_splashCalls = 0u;
    Check(qrSpawnLiquidSplash(nullptr, &splash) == QR_SUCCESS, "qrSpawnLiquidSplash succeeds");
    Check(g_splashCalls == 1u, "qrSpawnLiquidSplash forwards once");
    Check(Near(g_lastSplash.origin.data[0], 5.0f) &&
              Near(g_lastSplash.origin.data[1], -2.0f) &&
              Near(g_lastSplash.origin.data[2], 1.0f),
          "splash origin converts to meters");
    Check(Near(g_lastSplash.velocity.data[0], 4.0f) &&
              Near(g_lastSplash.velocity.data[1], 0.0f) &&
              Near(g_lastSplash.velocity.data[2], -6.0f),
          "splash velocity converts to m/s");
    Check(g_lastSplash.cluster == 77u && Near(g_lastSplash.sizeScale, 1.35f) &&
              Near(g_lastSplash.impactEnergy, 1.6f) && g_lastSplash.useCustomColor == QR_TRUE &&
              g_lastSplash.flags == QR_LIQUID_SPLASH_SCREEN_DROPS_BIT,
          "splash scalar and color fields stay invariant");
}

} // namespace

int main ()
{
    TestParticleBurstAdapter();
    TestSurfaceStainAdapter();
    TestVectorFieldAdapter();
    TestBloodClassification();
    TestDecalAdapter();
    TestMediumVolumeAdapter();
    TestLiquidSplashAdapter();
    TestMediumVolumesAdapter();
    TestGeometryStainObjectIdAdapter();
    TestMapMediaCorruptLeafBoundsAndNonAxial();
    TestMapMediaDiagonalWaterAirFree();
    TestMapMediaSkipsTeleOnlyWater();
    TestMapMediaSafeCompactionOverCap();
    TestMapMediaLargeMapCompactionFast();

    if (g_failures != 0)
    {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }

    std::printf("%d checks passed\n", g_checks);
    return 0;
}
