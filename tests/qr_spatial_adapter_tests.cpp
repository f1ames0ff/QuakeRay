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

#define QR_SPATIAL_ADAPTER_IMPLEMENTATION
#include "qr_spatial_adapter.h"
#include "rt_light_volume_local.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace
{

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition, ...)                        \
    do                                               \
    {                                                \
        g_checks++;                                  \
        if (!(condition))                            \
        {                                            \
            g_failures++;                            \
            std::printf("FAIL: ");                   \
            std::printf(__VA_ARGS__);                \
            std::printf("\n");                       \
        }                                            \
    } while (0)

bool ApproxEqual(float a, float b, float eps = 1e-6f)
{
    return std::fabs(a - b) <= eps * std::fmax(1.0f, std::fmax(std::fabs(a), std::fabs(b)));
}

struct CapturedState
{
    int dtalCalls = 0;
    std::vector<QrDtalGroupUploadInfo> dtalGroups;
    std::vector<QrDtalMemberUpload> dtalMembers;

    int clusterUploadCalls = 0;
    int clusterBeginCalls = 0;
    uint32_t clusterSliceCount = 0;
    QrClusterLightSourcesUploadInfo clusterInfo = {};
    std::vector<QrClusterLightSource> clusterLights;

    int drawFrameCalls = 0;
    QrDrawFrameInfo drawInfo = {};
    bool hasIllumination = false;
    QrDrawFrameIlluminationParams illumination = {};
    bool hasSky = false;
    QrDrawFrameSkyParams sky = {};

    std::vector<uint64_t> reachOverrideIds;
    std::vector<float> reachOverrideMeters;
    bool mockGenLocalVolume = false;
};

CapturedState g_captured;

void ResetCaptured()
{
    g_captured = {};
}

} // namespace

extern "C"
{

QrResult QRCONV qrUploadGeometry(QrInstance, const QrGeometryUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUpdateGeometryTransform(QrInstance, const QrUpdateTransformInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadRasterizedGeometry(QrInstance, const QrRasterizedGeometryUploadInfo *,
                                           const float *, const QrViewport *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadParticles(QrInstance, const QrParticleUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrSpawnParticleBurst(QrInstance, const QrParticleBurstInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadParticleEmitters(QrInstance, uint32_t, const QrParticleEmitterInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrSetVectorFieldVolumes(QrInstance, uint32_t, const QrVectorFieldVolume *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadDistortions(QrInstance, uint32_t, const QrDistortionPrimitive *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadDecal(QrInstance, const QrDecalUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadPortal(QrInstance, const QrPortalUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadSphericalLight(QrInstance, const QrSphericalLightUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadSpotLight(QrInstance, const QrSpotLightUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadPolygonalLight(QrInstance, const QrPolygonalLightUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadTexturedAreaLight(QrInstance, const QrTexturedAreaLightUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadTexturedAreaLights(QrInstance, const QrTexturedAreaLightUploadInfo *, uint32_t)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrSetLightGridReachOverrides(QrInstance, const uint64_t *pIds, const float *pReaches, uint32_t count)
{
    g_captured.reachOverrideIds.clear();
    g_captured.reachOverrideMeters.clear();
    if (pIds != nullptr && pReaches != nullptr && count > 0)
    {
        g_captured.reachOverrideIds.assign(pIds, pIds + count);
        g_captured.reachOverrideMeters.assign(pReaches, pReaches + count);
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrGenerateLocalLightVolumes(const QrLocalLightVolumeGenInfo *, QrLightVolumeLocal *pOutVolumes, uint32_t *pOutCount)
{
    if (pOutCount != nullptr)
    {
        if (g_captured.mockGenLocalVolume && pOutVolumes != nullptr)
        {
            pOutVolumes[0].origin = { { 16.0f, 32.0f, 48.0f } };
            pOutVolumes[0].bounds = 128.0f;
            pOutVolumes[0].halfExtents = { { 64.0f, 48.0f, 32.0f } };
            *pOutCount = 1u;
        }
        else
        {
            *pOutCount = 0u;
        }
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadDtalGroups(QrInstance, const QrDtalGroupUploadBatch *pUploadInfo)
{
    g_captured.dtalCalls++;
    g_captured.dtalGroups.clear();
    g_captured.dtalMembers.clear();
    if (pUploadInfo != nullptr)
    {
        if (pUploadInfo->pGroups != nullptr && pUploadInfo->groupCount > 0)
        {
            g_captured.dtalGroups.assign(pUploadInfo->pGroups, pUploadInfo->pGroups + pUploadInfo->groupCount);
        }
        if (pUploadInfo->pMembers != nullptr && pUploadInfo->memberCount > 0)
        {
            g_captured.dtalMembers.assign(pUploadInfo->pMembers, pUploadInfo->pMembers + pUploadInfo->memberCount);
        }
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadClusterLightSources(QrInstance, const QrClusterLightSourcesUploadInfo *pUploadInfo)
{
    g_captured.clusterUploadCalls++;
    g_captured.clusterLights.clear();
    if (pUploadInfo != nullptr)
    {
        g_captured.clusterInfo = *pUploadInfo;
        if (pUploadInfo->pLights != nullptr && pUploadInfo->numLights > 0)
        {
            g_captured.clusterLights.assign(pUploadInfo->pLights, pUploadInfo->pLights + pUploadInfo->numLights);
        }
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrBeginClusterLightSources(QrInstance, const QrClusterLightSourcesUploadInfo *pUploadInfo,
                                           uint32_t sliceCount)
{
    g_captured.clusterBeginCalls++;
    g_captured.clusterSliceCount = sliceCount;
    g_captured.clusterLights.clear();
    if (pUploadInfo != nullptr)
    {
        g_captured.clusterInfo = *pUploadInfo;
        if (pUploadInfo->pLights != nullptr && pUploadInfo->numLights > 0)
        {
            g_captured.clusterLights.assign(pUploadInfo->pLights, pUploadInfo->pLights + pUploadInfo->numLights);
        }
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadWorldLights(QrInstance, const QrWorldLightsUploadInfo *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrSetFogVolumes(QrInstance, uint32_t, const QrFogVolume *)
{
    return QR_SUCCESS;
}

QrResult QRCONV qrDrawFrame(QrInstance, const QrDrawFrameInfo *pDrawInfo)
{
    g_captured.drawFrameCalls++;
    g_captured.hasIllumination = false;
    g_captured.hasSky = false;
    if (pDrawInfo != nullptr)
    {
        g_captured.drawInfo = *pDrawInfo;
        if (pDrawInfo->pIlluminationParams != nullptr)
        {
            g_captured.hasIllumination = true;
            g_captured.illumination = *pDrawInfo->pIlluminationParams;
        }
        if (pDrawInfo->pSkyParams != nullptr)
        {
            g_captured.hasSky = true;
            g_captured.sky = *pDrawInfo->pSkyParams;
        }
    }
    return QR_SUCCESS;
}

} // extern "C"

namespace
{

constexpr float kUnit = QR_QUAKE_UNIT_IN_METERS;
constexpr float kArea = kUnit * kUnit;

void TestDtalGroupEstimatedPowerConversion()
{
    ResetCaptured();

    QrDtalGroupUploadInfo group = {};
    group.uniqueID = 42u;
    group.color = { { 12.0f, 8.0f, 4.0f } };
    group.center = { { 160.0f, -80.0f, 40.0f } };
    group.normal = { { 0.0f, 0.0f, -1.0f } };
    group.boundsMin = { { 120.0f, -120.0f, 40.0f } };
    group.boundsMax = { { 200.0f, -40.0f, 40.0f } };
    group.area = 1600.0f;
    group.meanEmiss = 0.75f;
    group.reach = 800.0f;
    group.estimatedPower = 3200.0f;
    group.boundsRadius = 60.0f;
    group.memberBase = 0u;
    group.memberCount = 1u;

    QrDtalMemberUpload member = {};
    member.A = { { 80.0f, 0.0f, 0.0f } };
    member.B = { { 0.0f, 80.0f, 0.0f } };
    member.C = { { 120.0f, -120.0f, 40.0f } };
    member.area = 1600.0f;

    const QrDtalGroupUploadBatch batch = {
        1u,
        &group,
        1u,
        &member,
    };

    const QrResult res = QR_QuakeUploadDtalGroups(nullptr, &batch);
    CHECK(res == QR_SUCCESS, "QR_QuakeUploadDtalGroups must succeed");
    CHECK(g_captured.dtalCalls == 1 && g_captured.dtalGroups.size() == 1 && g_captured.dtalMembers.size() == 1,
          "DTAL batch must forward 1 group and 1 member");

    const QrDtalGroupUploadInfo &outGroup = g_captured.dtalGroups[0];
    CHECK(ApproxEqual(outGroup.center.data[0], 160.0f * kUnit), "group.center.x mismatch");
    CHECK(ApproxEqual(outGroup.center.data[1], -80.0f * kUnit), "group.center.y mismatch");
    CHECK(ApproxEqual(outGroup.center.data[2], 40.0f * kUnit), "group.center.z mismatch");
    CHECK(ApproxEqual(outGroup.boundsMin.data[0], 120.0f * kUnit), "group.boundsMin.x mismatch");
    CHECK(ApproxEqual(outGroup.boundsMax.data[1], -40.0f * kUnit), "group.boundsMax.y mismatch");
    CHECK(ApproxEqual(outGroup.area, 1600.0f * kArea), "group.area must scale by 0.025^2");
    CHECK(ApproxEqual(outGroup.reach, 800.0f * kUnit), "group.reach must scale by 0.025");
    CHECK(ApproxEqual(outGroup.estimatedPower, 3200.0f * kArea),
          "group.estimatedPower must scale by 0.025^2 (got %f)", outGroup.estimatedPower);
    CHECK(ApproxEqual(outGroup.boundsRadius, 60.0f * kUnit), "group.boundsRadius must scale by 0.025");
    CHECK(ApproxEqual(outGroup.color.data[0], 12.0f) && ApproxEqual(outGroup.meanEmiss, 0.75f),
          "group radiance and meanEmiss must remain unchanged");

    const QrDtalMemberUpload &outMember = g_captured.dtalMembers[0];
    CHECK(ApproxEqual(outMember.A.data[0], 80.0f * kUnit), "member.A must scale by 0.025");
    CHECK(ApproxEqual(outMember.B.data[1], 80.0f * kUnit), "member.B must scale by 0.025");
    CHECK(ApproxEqual(outMember.C.data[2], 40.0f * kUnit), "member.C must scale by 0.025");
    CHECK(ApproxEqual(outMember.area, 1600.0f * kArea), "member.area must scale by 0.025^2");

    CHECK(ApproxEqual(group.estimatedPower, 3200.0f), "input group.estimatedPower must not be mutated");
}

void TestClusterLightSourcePowerConversion()
{
    ResetCaptured();

    QrClusterLightSource sources[2] = {};
    sources[0].uniqueID = 100u;
    sources[0].origin = { { 400.0f, 200.0f, -40.0f } };
    sources[0].reach = 1000.0f;
    sources[0].radius = 20.0f;
    sources[0].power = 4800.0f;

    sources[1].uniqueID = 101u;
    sources[1].origin = { { -80.0f, 0.0f, 80.0f } };
    sources[1].reach = 400.0f;
    sources[1].radius = 0.0f;
    sources[1].power = 0.0f;

    QrClusterLightSourcesUploadInfo info = {};
    info.numLights = 2u;
    info.pLights = sources;
    info.topUpReach = 1200.0f;
    info.viewOrigin = { { 40.0f, -80.0f, 120.0f } };

    const QrResult res = QR_QuakeBeginClusterLightSources(nullptr, &info, 4u);
    CHECK(res == QR_SUCCESS, "QR_QuakeBeginClusterLightSources must succeed");
    CHECK(g_captured.clusterBeginCalls == 1 && g_captured.clusterSliceCount == 4u,
          "Begin cluster upload must forward slice count");
    CHECK(ApproxEqual(g_captured.clusterInfo.topUpReach, 1200.0f * kUnit), "topUpReach mismatch");
    CHECK(ApproxEqual(g_captured.clusterInfo.viewOrigin.data[0], 40.0f * kUnit), "viewOrigin.x mismatch");
    CHECK(g_captured.clusterLights.size() == 2u, "cluster light count mismatch");

    CHECK(ApproxEqual(g_captured.clusterLights[0].origin.data[0], 400.0f * kUnit), "source[0].origin.x mismatch");
    CHECK(ApproxEqual(g_captured.clusterLights[0].reach, 1000.0f * kUnit), "source[0].reach mismatch");
    CHECK(ApproxEqual(g_captured.clusterLights[0].radius, 20.0f * kUnit), "source[0].radius mismatch");
    CHECK(ApproxEqual(g_captured.clusterLights[0].power, 4800.0f * kArea),
          "source[0].power must scale by 0.025^2 (got %f)", g_captured.clusterLights[0].power);
    CHECK(ApproxEqual(g_captured.clusterLights[1].power, 0.0f), "zero cluster power must remain zero");
    CHECK(ApproxEqual(sources[0].power, 4800.0f), "input source.power must not be mutated");
}

void TestDrawFrameIdTech8IlluminationConversion()
{
    ResetCaptured();

    QrDrawFrameIlluminationParams illum = {};
    illum.idTech8Configured = QR_TRUE;
    illum.cellWorldSize = 80.0f;
    illum.sunBounceRange = 400.0f;
    illum.radianceCacheCellSize = 10.0f;
    illum.radianceCacheLodDistance = 1024.0f;
    illum.radianceCacheAge = 30.0f;
    illum.lightVolumeWeight = 0.25f;
    illum.lightVolumeRays = 16u;
    illum.lightVolumeLocalCount = 2u;
    illum.lightVolumeLocal[0].origin = { { 160.0f, -320.0f, 80.0f } };
    illum.lightVolumeLocal[0].bounds = 512.0f;
    illum.lightVolumeLocal[1].origin = { { -40.0f, 120.0f, 240.0f } };
    illum.lightVolumeLocal[1].bounds = 256.0f;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 1u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.5f;
    illum.ssdoRadius = 18.0f;
    illum.asyncComputeEnabled = 1u;

    QrDrawFrameSkyParams sky = {};
    sky.skyViewerPosition = { { 80.0f, -40.0f, 120.0f } };
    sky.lightShaftsDensity = 0.002f;
    sky.lightShaftsAlbedo = 0.8f;

    QrDrawFrameInfo frame = {};
    frame.pIlluminationParams = &illum;
    frame.pSkyParams = &sky;

    const QrResult res = QR_QuakeDrawFrame(nullptr, &frame);
    CHECK(res == QR_SUCCESS && g_captured.drawFrameCalls == 1 && g_captured.hasIllumination && g_captured.hasSky,
          "QR_QuakeDrawFrame must forward illumination and sky params");

    CHECK(ApproxEqual(g_captured.sky.skyViewerPosition.data[0], 80.0f * kUnit) &&
              ApproxEqual(g_captured.sky.skyViewerPosition.data[1], -40.0f * kUnit) &&
              ApproxEqual(g_captured.sky.skyViewerPosition.data[2], 120.0f * kUnit),
          "skyViewerPosition mismatch");
    CHECK(ApproxEqual(g_captured.sky.lightShaftsDensity, 0.002f / kUnit),
          "sky.lightShaftsDensity must scale by 1/0.025 = 40.0 (got %f)", g_captured.sky.lightShaftsDensity);
    CHECK(ApproxEqual(g_captured.sky.lightShaftsAlbedo, 0.8f), "sky.lightShaftsAlbedo must remain unchanged");
    CHECK(ApproxEqual(sky.lightShaftsDensity, 0.002f), "input sky.lightShaftsDensity must not be mutated");

    const QrDrawFrameIlluminationParams &out = g_captured.illumination;
    CHECK(ApproxEqual(out.cellWorldSize, 80.0f * kUnit), "cellWorldSize mismatch");
    CHECK(ApproxEqual(out.sunBounceRange, 400.0f * kUnit), "sunBounceRange mismatch");
    CHECK(ApproxEqual(out.radianceCacheCellSize, 10.0f * kUnit), "radianceCacheCellSize mismatch");
    CHECK(ApproxEqual(out.radianceCacheLodDistance, 1024.0f * kUnit), "radianceCacheLodDistance mismatch");
    CHECK(ApproxEqual(out.radianceCacheAge, 30.0f), "radianceCacheAge must remain in seconds");
    CHECK(ApproxEqual(out.lightVolumeWeight, 0.25f) && out.lightVolumeRays == 16u,
          "non-spatial light volume params must remain unchanged");
    CHECK(out.lightVolumeLocalCount == 2u, "lightVolumeLocalCount mismatch");
    CHECK(ApproxEqual(out.lightVolumeLocal[0].origin.data[0], 160.0f * kUnit) &&
              ApproxEqual(out.lightVolumeLocal[0].origin.data[1], -320.0f * kUnit) &&
              ApproxEqual(out.lightVolumeLocal[0].origin.data[2], 80.0f * kUnit),
          "lightVolumeLocal[0].origin mismatch");
    CHECK(ApproxEqual(out.lightVolumeLocal[0].bounds, 512.0f * kUnit), "lightVolumeLocal[0].bounds mismatch");
    CHECK(ApproxEqual(out.lightVolumeLocal[1].origin.data[2], 240.0f * kUnit) &&
              ApproxEqual(out.lightVolumeLocal[1].bounds, 256.0f * kUnit),
          "lightVolumeLocal[1] mismatch");
    CHECK(out.finalGatherEnabled == 1u && out.finalGatherQuality == 1u &&
              out.ssdoEnabled == 1u && ApproxEqual(out.ssdoStrength, 1.5f) &&
              ApproxEqual(out.ssdoRadius, 18.0f * kUnit) && out.asyncComputeEnabled == 1u,
          "Wave 3 illumination params & ssdoRadius meter conversion mismatch");
    CHECK(QR_LIGHT_VOLUME_MAX_LOCAL == 100u, "Wave 3 local light volume budget must be 100");
}

void TestLightVolumeLocalResetAndBoundsValidation()
{
    RT_LightVolumeLocalReset();
    CHECK(RT_LightVolumeLocalCount() == 0, "fresh local volume store must be empty");

    const float originA[3] = { 400.0f, -200.0f, 120.0f };
    const float badOrigin[3] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
    CHECK(RT_LightVolumeLocalAdd(originA, 0.0f) == RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS, "zero bounds must fail");
    CHECK(RT_LightVolumeLocalAdd(originA, -10.0f) == RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS, "negative bounds must fail");
    CHECK(RT_LightVolumeLocalAdd(originA, std::numeric_limits<float>::quiet_NaN()) == RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS,
          "NaN bounds must fail");
    CHECK(RT_LightVolumeLocalAdd(badOrigin, 512.0f) == RT_LIGHT_VOLUME_LOCAL_ERR_ORIGIN, "NaN origin must fail");
    CHECK(RT_LightVolumeLocalAdd(nullptr, 512.0f) == RT_LIGHT_VOLUME_LOCAL_ERR_ORIGIN, "null origin must fail");
    CHECK(RT_LightVolumeLocalCount() == 0, "rejected adds must not increment count");

    for (int i = 0; i < QR_LIGHT_VOLUME_MAX_LOCAL; i++)
    {
        const float origin[3] = { float(i * 40), float(i * -80), 40.0f };
        CHECK(RT_LightVolumeLocalAdd(origin, 256.0f + float(i * 40)) == i, "slot %d add failed", i);
    }
    CHECK(RT_LightVolumeLocalCount() == QR_LIGHT_VOLUME_MAX_LOCAL, "store must hold QR_LIGHT_VOLUME_MAX_LOCAL slots");
    CHECK(RT_LightVolumeLocalAdd(originA, 512.0f) == RT_LIGHT_VOLUME_LOCAL_ERR_FULL, "overflow add must fail");

    QrDrawFrameIlluminationParams illum = {};
    RT_LightVolumeLocalFill(&illum);
    CHECK(illum.lightVolumeLocalCount == uint32_t(QR_LIGHT_VOLUME_MAX_LOCAL), "fill must emit all active slots");

    ResetCaptured();
    QrDrawFrameInfo frame = {};
    frame.pIlluminationParams = &illum;
    QR_QuakeDrawFrame(nullptr, &frame);
    CHECK(g_captured.hasIllumination &&
              g_captured.illumination.lightVolumeLocalCount == uint32_t(QR_LIGHT_VOLUME_MAX_LOCAL) &&
              ApproxEqual(g_captured.illumination.lightVolumeLocal[2].origin.data[0], 80.0f * kUnit) &&
              ApproxEqual(g_captured.illumination.lightVolumeLocal[2].bounds, 336.0f * kUnit),
          "populated local volumes must convert cleanly through QR_QuakeDrawFrame");

    // Simulate map change (R_NewMap / CL_ClearState / CL_Disconnect)
    RT_LightVolumeLocalReset();
    CHECK(RT_LightVolumeLocalCount() == 0, "RT_LightVolumeLocalReset must clear local count");
    CHECK(RT_LightVolumeLocalGet(0) == nullptr, "cleared store must return nullptr for slot 0");

    const float boxOrigin[3] = { 160.0f, -80.0f, 120.0f };
    const float boxHalf[3] = { 320.0f, 96.0f, 140.0f };
    CHECK(RT_LightVolumeLocalAddBox(boxOrigin, boxHalf) == 0, "non-uniform AABB local volume add must succeed");
    QrDrawFrameIlluminationParams boxIllum = {};
    RT_LightVolumeLocalFill(&boxIllum);
    ResetCaptured();
    QrDrawFrameInfo boxFrame = {};
    boxFrame.pIlluminationParams = &boxIllum;
    QR_QuakeDrawFrame(nullptr, &boxFrame);
    CHECK(g_captured.hasIllumination &&
              ApproxEqual(g_captured.illumination.lightVolumeLocal[0].halfExtents.data[0], 320.0f * kUnit) &&
              ApproxEqual(g_captured.illumination.lightVolumeLocal[0].halfExtents.data[1], 96.0f * kUnit) &&
              ApproxEqual(g_captured.illumination.lightVolumeLocal[0].halfExtents.data[2], 140.0f * kUnit),
          "non-uniform halfExtents must convert to meters through QR_QuakeDrawFrame");

    const uint64_t overrideUids[2] = { 101ull, 202ull };
    const float overrideReachesQuake[2] = { 480.0f, 960.0f };
    QR_QuakeSetLightGridReachOverrides(nullptr, overrideUids, overrideReachesQuake, 2u);
    CHECK(g_captured.reachOverrideMeters.size() == 2u &&
              ApproxEqual(g_captured.reachOverrideMeters[0], 480.0f * kUnit) &&
              ApproxEqual(g_captured.reachOverrideMeters[1], 960.0f * kUnit),
          "QR_QuakeSetLightGridReachOverrides must scale Quake-unit reaches into meters");

    RT_LightVolumeLocalReset();
    QrDrawFrameIlluminationParams afterMapChange = {};
    afterMapChange.lightVolumeLocalCount = 99u;
    RT_LightVolumeLocalFill(&afterMapChange);
    CHECK(afterMapChange.lightVolumeLocalCount == 0u,
          "after map-change reset, illumination params must receive 0 local volumes");

    g_captured.mockGenLocalVolume = true;
    QrLocalLightVolumeGenInfo genInfo = {};
    RT_LightVolumeLocalSetHasSavedBlock(1);
    CHECK(RT_LightVolumeLocalHasSavedBlock() == 1,
          "RT_LightVolumeLocalSetHasSavedBlock(1) must set saved-block flag");
    CHECK(RT_LightVolumeLocalAutoGenerate(&genInfo) == 0 && RT_LightVolumeLocalCount() == 0,
          "saved-block flag must suppress RT_LightVolumeLocalAutoGenerate overwrite");
    RT_LightVolumeLocalReset();
    CHECK(RT_LightVolumeLocalHasSavedBlock() == 0,
          "RT_LightVolumeLocalReset must clear saved-block flag");
    CHECK(RT_LightVolumeLocalAutoGenerate(&genInfo) == 1 && RT_LightVolumeLocalCount() == 1,
          "RT_LightVolumeLocalAutoGenerate must populate when saved-block flag is cleared");
    g_captured.mockGenLocalVolume = false;
    RT_LightVolumeLocalReset();
}

} // namespace

int main()
{
    TestDtalGroupEstimatedPowerConversion();
    TestClusterLightSourcePowerConversion();
    TestDrawFrameIdTech8IlluminationConversion();
    TestLightVolumeLocalResetAndBoundsValidation();

    std::printf("qr_spatial_adapter_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
