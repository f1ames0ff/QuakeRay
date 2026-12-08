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

#include "r_fluid_fx_math.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace
{

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond, ...)                              \
    do                                                \
    {                                                 \
        g_checks++;                                   \
        if (!(cond))                                  \
        {                                             \
            g_failures++;                             \
            std::printf("FAIL: ");                    \
            std::printf(__VA_ARGS__);                 \
            std::printf("\n");                        \
        }                                             \
    } while (0)

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

int SampleHorizontalPool(const float pos[3], void *)
{
    return (pos[2] < 100.0f) ? QR_PARTICLE_MEDIUM_WATER : QR_PARTICLE_MEDIUM_AIR;
}

int SampleVerticalWaterfall(const float pos[3], void *)
{
    return (pos[0] < 50.0f) ? QR_PARTICLE_MEDIUM_SLIME : QR_PARTICLE_MEDIUM_AIR;
}

void TestMergeLeafBoxesAndCap()
{
    // Two touching water strips with matching Y/Z merge cleanly; L-corner / separated do not bloat;
    // lava receives higher priority and PASS_THROUGH_SURFACE_BIT.
    std::vector<fluid_leaf_box_t> simple = {
        { QR_PARTICLE_MEDIUM_WATER, { 0.0f, 0.0f, 0.0f }, { 64.0f, 64.0f, 32.0f } },
        { QR_PARTICLE_MEDIUM_WATER, { 64.0f, 0.0f, 0.0f }, { 128.0f, 64.0f, 32.0f } },
        { QR_PARTICLE_MEDIUM_SLIME, { 300.0f, 0.0f, -64.0f }, { 364.0f, 64.0f, 0.0f } },
        { QR_PARTICLE_MEDIUM_LAVA,  { 500.0f, 0.0f, -64.0f }, { 564.0f, 64.0f, 0.0f } },
    };
    QrMediumVolume out[QR_MAX_MEDIUM_VOLUMES] = {};
    const uint32_t mergedCount = R_FluidFX_MergeLeafBoxes(
        simple.data(), simple.size(), out, QR_MAX_MEDIUM_VOLUMES);
    CHECK(mergedCount == 3u, "Touching same-kind leaf boxes must merge into 3 total volumes");

    bool sawWater = false, sawSlime = false, sawLava = false;
    for (uint32_t i = 0; i < mergedCount; i++)
    {
        if (out[i].kind == QR_PARTICLE_MEDIUM_WATER)
        {
            sawWater = true;
            CHECK(Near(out[i].worldFromLocal.matrix[0][0], 64.0f) &&
                      Near(out[i].worldFromLocal.matrix[0][3], 64.0f) &&
                      out[i].priority == 10 && out[i].flags == 0u,
                  "Merged water box extents/center/priority mismatch");
        }
        else if (out[i].kind == QR_PARTICLE_MEDIUM_SLIME)
        {
            sawSlime = true;
            CHECK(out[i].priority == 20 && out[i].flags == 0u, "Slime priority/flags mismatch");
        }
        else if (out[i].kind == QR_PARTICLE_MEDIUM_LAVA)
        {
            sawLava = true;
            CHECK(out[i].priority == 30 &&
                      (out[i].flags & QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT) != 0u,
                  "Lava must carry priority 30 and PASS_THROUGH_SURFACE_BIT");
        }
    }
    CHECK(sawWater && sawSlime && sawLava, "All 3 liquid media types must survive merge");

    // Stress > 256 separated boxes -> must fold down to <= QR_MAX_MEDIUM_VOLUMES.
    std::vector<fluid_leaf_box_t> many;
    many.reserve(320u);
    for (int i = 0; i < 320; i++)
    {
        fluid_leaf_box_t b = {};
        b.kind = QR_PARTICLE_MEDIUM_WATER;
        const float x = float(i) * 40.0f;
        b.mins[0] = x;        b.mins[1] = 0.0f;  b.mins[2] = 0.0f;
        b.maxs[0] = x + 16.0f; b.maxs[1] = 16.0f; b.maxs[2] = 16.0f;
        many.push_back(b);
    }
    const uint32_t cappedCount = R_FluidFX_MergeLeafBoxes(
        many.data(), many.size(), out, QR_MAX_MEDIUM_VOLUMES);
    CHECK(cappedCount == QR_MAX_MEDIUM_VOLUMES,
          "Large map leaf count must fold cleanly to QR_MAX_MEDIUM_VOLUMES (256)");
}

void TestBinarySearchCrossingAndNormal()
{
    const float pAir[3] = { 10.0f, 20.0f, 128.0f };
    const float pLiq[3] = { 10.0f, 20.0f, 80.0f };
    float hit[3] = {};
    int32_t kind = 0;
    int airToLiq = 0;
    CHECK(R_FluidFX_BinarySearchCrossing(SampleHorizontalPool, nullptr, pAir, pLiq,
                                         QR_PARTICLE_MEDIUM_AIR, QR_PARTICLE_MEDIUM_WATER,
                                         hit, &kind, &airToLiq) == 1,
          "BinarySearchCrossing must detect horizontal pool surface");
    CHECK(airToLiq == 1 && kind == QR_PARTICLE_MEDIUM_WATER &&
              Near(hit[2], 100.0f, 0.25f),
          "BinarySearchCrossing must converge within 0.25u of z=100 water plane");

    float normal[3] = {};
    const float upHint[3] = { 0.0f, 0.0f, 1.0f };
    R_FluidFX_ProbeSurfaceNormal(SampleHorizontalPool, nullptr, hit, upHint, normal);
    CHECK(Near(normal[0], 0.0f) && Near(normal[1], 0.0f) && Near(normal[2], 1.0f),
          "Horizontal pool normal must be +Z");

    const float pDryX[3] = { 70.0f, 0.0f, 50.0f };
    const float pWetX[3] = { 30.0f, 0.0f, 50.0f };
    CHECK(R_FluidFX_BinarySearchCrossing(SampleVerticalWaterfall, nullptr, pDryX, pWetX,
                                         QR_PARTICLE_MEDIUM_AIR, QR_PARTICLE_MEDIUM_SLIME,
                                         hit, &kind, &airToLiq) == 1,
          "BinarySearchCrossing must detect vertical waterfall curtain");
    CHECK(kind == QR_PARTICLE_MEDIUM_SLIME && Near(hit[0], 50.0f, 0.25f),
          "Waterfall crossing must converge to x=50");
    R_FluidFX_ProbeSurfaceNormal(SampleVerticalWaterfall, nullptr, hit, upHint, normal);
    CHECK(Near(normal[0], 1.0f) && Near(normal[1], 0.0f) && Near(normal[2], 0.0f),
          "Vertical waterfall normal must point into dry +X air side");
}

void TestEntityCrossingTeleportAndWakeCadence()
{
    fluid_entity_state_t st = {};
    fluid_entity_action_t act = {};

    const float f0[3] = { 0.0f, 0.0f, 120.0f };
    const float c0[3] = { 0.0f, 0.0f, 144.0f };
    const float t0[3] = { 0.0f, 0.0f, 168.0f };
    R_FluidFX_EvaluateEntityCrossing(&st, f0, c0, t0,
                                     QR_PARTICLE_MEDIUM_AIR, QR_PARTICLE_MEDIUM_AIR,
                                     QR_PARTICLE_MEDIUM_AIR, 16.0f, 48.0f, 1.00, &act);
    CHECK(act.kind == FLUID_ACTION_NONE && st.valid == 1u,
          "First frame must initialize state without spurious splash");

    // Plunge into water at next step (dt = 0.05s).
    const float f1[3] = { 4.0f, 0.0f, 92.0f };
    const float c1[3] = { 4.0f, 0.0f, 116.0f };
    const float t1[3] = { 4.0f, 0.0f, 140.0f };
    R_FluidFX_EvaluateEntityCrossing(&st, f1, c1, t1,
                                     QR_PARTICLE_MEDIUM_WATER, QR_PARTICLE_MEDIUM_AIR,
                                     QR_PARTICLE_MEDIUM_AIR, 16.0f, 48.0f, 1.05, &act);
    CHECK(act.kind == FLUID_ACTION_ENTRY && act.impact_energy >= 0.40f && act.size_scale > 0.5f,
          "Air->Liquid transition must emit entry splash");

    // Immediate frame while wading fast: first wake triggers cleanly.
    const float f2[3] = { 24.0f, 0.0f, 92.0f };
    const float c2[3] = { 24.0f, 0.0f, 116.0f };
    const float t2[3] = { 24.0f, 0.0f, 140.0f };
    R_FluidFX_EvaluateEntityCrossing(&st, f2, c2, t2,
                                     QR_PARTICLE_MEDIUM_WATER, QR_PARTICLE_MEDIUM_AIR,
                                     QR_PARTICLE_MEDIUM_AIR, 16.0f, 48.0f, 1.10, &act);
    CHECK(act.kind == FLUID_ACTION_WAKE &&
              (act.flags & QR_LIQUID_SPLASH_DISABLE_STAIN_BIT) != 0u,
          "Wading above threshold must emit wake with DISABLE_STAIN_BIT");

    // Next step 0.03s later must throttle under wake cadence.
    const float f3[3] = { 34.0f, 0.0f, 92.0f };
    const float c3[3] = { 34.0f, 0.0f, 116.0f };
    const float t3[3] = { 34.0f, 0.0f, 140.0f };
    R_FluidFX_EvaluateEntityCrossing(&st, f3, c3, t3,
                                     QR_PARTICLE_MEDIUM_WATER, QR_PARTICLE_MEDIUM_AIR,
                                     QR_PARTICLE_MEDIUM_AIR, 16.0f, 48.0f, 1.13, &act);
    CHECK(act.kind == FLUID_ACTION_NONE, "Rapid subsequent wading frame must obey cadence throttle");

    // Liquid -> Air exit emits EXIT with DISABLE_BUBBLES_BIT.
    const float f4[3] = { 44.0f, 0.0f, 108.0f };
    const float c4[3] = { 44.0f, 0.0f, 132.0f };
    const float t4[3] = { 44.0f, 0.0f, 156.0f };
    R_FluidFX_EvaluateEntityCrossing(&st, f4, c4, t4,
                                     QR_PARTICLE_MEDIUM_AIR, QR_PARTICLE_MEDIUM_AIR,
                                     QR_PARTICLE_MEDIUM_AIR, 16.0f, 48.0f, 1.20, &act);
    CHECK(act.kind == FLUID_ACTION_EXIT &&
              (act.flags & QR_LIQUID_SPLASH_DISABLE_BUBBLES_BIT) != 0u,
          "Liquid->Air transition must emit exit splash with DISABLE_BUBBLES_BIT");

    // Teleport (>256u) across water boundary must suppress splash.
    const float fTel[3] = { 900.0f, 0.0f, 80.0f };
    const float cTel[3] = { 900.0f, 0.0f, 104.0f };
    const float tTel[3] = { 900.0f, 0.0f, 128.0f };
    R_FluidFX_EvaluateEntityCrossing(&st, fTel, cTel, tTel,
                                     QR_PARTICLE_MEDIUM_WATER, QR_PARTICLE_MEDIUM_AIR,
                                     QR_PARTICLE_MEDIUM_AIR, 16.0f, 48.0f, 1.25, &act);
    CHECK(act.kind == FLUID_ACTION_NONE, "Teleport displacement > 256u must suppress splash");

    // Savegame/time rewind (time_now < last_update_time) must suppress splash.
    R_FluidFX_EvaluateEntityCrossing(&st, f0, c0, t0,
                                     QR_PARTICLE_MEDIUM_AIR, QR_PARTICLE_MEDIUM_AIR,
                                     QR_PARTICLE_MEDIUM_AIR, 16.0f, 48.0f, 0.50, &act);
    CHECK(act.kind == FLUID_ACTION_NONE, "Backwards/savegame clock jump must suppress splash");
}

void TestBudgetAndDedup()
{
    fluid_splash_budget_t b = {};
    R_FluidFX_ResetBudget(&b, 1);

    const float p0[3] = { 10.0f, 20.0f, 30.0f };
    const float pNear[3] = { 14.0f, 20.0f, 30.0f };
    CHECK(R_FluidFX_TryAcceptSplashBudget(&b, p0, QR_PARTICLE_MEDIUM_WATER, 1.0f, 2.00) == 1,
          "First splash must be accepted");
    CHECK(R_FluidFX_TryAcceptSplashBudget(&b, pNear, QR_PARTICLE_MEDIUM_WATER, 1.1f, 2.02) == 0,
          "Nearby duplicate within 16u and 0.05s at similar energy must be deduplicated");
    CHECK(R_FluidFX_TryAcceptSplashBudget(&b, pNear, QR_PARTICLE_MEDIUM_WATER, 2.0f, 2.02) == 1,
          "Significantly stronger nearby splash (>1.4x energy) must override dedup");

    uint32_t accepted = b.frame_count;
    for (int i = 0; i < 30; i++)
    {
        const float p[3] = { float(i) * 64.0f + 100.0f, 0.0f, 0.0f };
        if (R_FluidFX_TryAcceptSplashBudget(&b, p, QR_PARTICLE_MEDIUM_WATER, 1.0f, 2.03))
            accepted++;
    }
    CHECK(accepted == R_FLUID_FX_MAX_FRAME_SPLASHES && b.frame_count == R_FLUID_FX_MAX_FRAME_SPLASHES,
          "Per-frame cap must stop accepting above R_FLUID_FX_MAX_FRAME_SPLASHES (20)");
}

} // namespace

int main()
{
    TestMergeLeafBoxesAndCap();
    TestBinarySearchCrossingAndNormal();
    TestEntityCrossingTeleportAndWakeCadence();
    TestBudgetAndDedup();

    if (g_failures != 0)
    {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }

    std::printf("%d checks passed\n", g_checks);
    return 0;
}
