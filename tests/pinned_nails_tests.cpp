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

#include "r_pinned_nails_math.h"

#include <cmath>
#include <cstdint>
#include <iostream>

namespace
{

int g_failures = 0;

void Check (bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << "\n";
        g_failures++;
    }
}

bool Near (float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

bool Near3 (const float a[3], const float b[3], float eps = 1e-3f)
{
    return Near(a[0], b[0], eps) && Near(a[1], b[1], eps) && Near(a[2], b[2], eps);
}

void TransformPointRigid (const float inPt[3], const float translate[3], float yawDeg, float pitchDeg, float outPt[3])
{
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float     cy = std::cos(yawDeg * kDegToRad);
    const float     sy = std::sin(yawDeg * kDegToRad);
    const float     cp = std::cos(pitchDeg * kDegToRad);
    const float     sp = std::sin(pitchDeg * kDegToRad);

    // Pitch around +Y then Yaw around +Z.
    const float px = inPt[0] * cp + inPt[2] * sp;
    const float py = inPt[1];
    const float pz = -inPt[0] * sp + inPt[2] * cp;

    outPt[0] = px * cy - py * sy + translate[0];
    outPt[1] = px * sy + py * cy + translate[1];
    outPt[2] = pz + translate[2];
}

void RotateDirRigid (const float inDir[3], float yawDeg, float pitchDeg, float outDir[3])
{
    const float zeroT[3] = {0.0f, 0.0f, 0.0f};
    TransformPointRigid(inDir, zeroT, yawDeg, pitchDeg, outDir);
}

void TransformRawLocalX (const QrTransform &t, float rawX, float outPt[3])
{
    for (int r = 0; r < 3; r++)
    {
        outPt[r] = t.matrix[r][0] * rawX + t.matrix[r][3];
    }
}

void TestRayEntryPicksFrontFace ()
{
    // Two parallel triangles along X: front at X = -8, back at X = +8.
    const float verts[18] = {
        -8.0f, -10.0f, -10.0f,
        -8.0f,  10.0f, -10.0f,
        -8.0f,   0.0f,  10.0f,
         8.0f, -10.0f, -10.0f,
         8.0f,  10.0f, -10.0f,
         8.0f,   0.0f,  10.0f,
    };
    const uint32_t indices[6] = {0u, 1u, 2u, 3u, 4u, 5u};

    pinned_ray_query_t query = {};
    query.impactOrg[0] = 0.0f;
    query.impactOrg[1] = 0.0f;
    query.impactOrg[2] = 0.0f;
    query.rayDir[0] = 1.0f;
    query.rayDir[1] = 0.0f;
    query.rayDir[2] = 0.0f;
    query.rayHalfSpan = 32.0f;
    query.maxSnapDist = 20.0f;

    pinned_tri_hit_t hit = {};
    Check(PinnedNail_TraceTriangles(verts, 6u, indices, 6u, &query, &hit) == 1, "ray trace hits slab");
    Check(hit.directHit == 1, "direct ray hit sets directHit=1");
    Check(hit.triIndex == 0u, "ray trace picks front entry triangle (tri 0) rather than back triangle (tri 1)");
    Check(Near(hit.hitPos[0], -8.0f) && Near(hit.hitPos[1], 0.0f) && Near(hit.hitPos[2], 0.0f),
          "ray hit lands on front entry plane X=-8");
}

void TestClosestTriangleSnapAndReject ()
{
    const float verts[9] = {
        10.0f, -6.0f, -6.0f,
        10.0f,  6.0f, -6.0f,
        10.0f,  0.0f,  6.0f,
    };
    const uint32_t indices[3] = {0u, 1u, 2u};

    pinned_ray_query_t nearQuery = {};
    nearQuery.impactOrg[0] = 22.0f; // 12 units away from plane X=10 along missed +Y ray
    nearQuery.impactOrg[1] = 0.0f;
    nearQuery.impactOrg[2] = 0.0f;
    nearQuery.rayDir[0] = 0.0f;
    nearQuery.rayDir[1] = 1.0f;
    nearQuery.rayDir[2] = 0.0f;
    nearQuery.rayHalfSpan = 20.0f;
    nearQuery.maxSnapDist = 15.0f;

    pinned_tri_hit_t hit = {};
    Check(PinnedNail_TraceTriangles(verts, 3u, indices, 3u, &nearQuery, &hit) == 1, "snap succeeds inside maxSnapDist");
    Check(hit.directHit == 0, "snap fallback sets directHit=0");
    Check(Near(hit.distance, 12.0f, 1e-2f), "snap distance matches closest-point distance");
    Check(hit.bary[0] > 0.04f && hit.bary[1] > 0.04f && hit.bary[2] > 0.04f,
          "snap insets barycentrics inside triangle interior");
    Check(Near(hit.bary[0] + hit.bary[1] + hit.bary[2], 1.0f, 1e-4f), "snap barycentrics sum to 1");

    pinned_ray_query_t farQuery = nearQuery;
    farQuery.maxSnapDist = 8.0f;
    Check(PinnedNail_TraceTriangles(verts, 3u, indices, 3u, &farQuery, &hit) == 0,
          "snap rejects triangle beyond maxSnapDist");
}

void TestTriangleFrameInvarianceAndMorph ()
{
    const float v0[3] = {0.0f, -8.0f, 0.0f};
    const float v1[3] = {0.0f,  8.0f, 0.0f};
    const float v2[3] = {0.0f,  0.0f, 12.0f};
    const float bary[3] = {0.35f, 0.40f, 0.25f};
    const float rayDir[3] = {0.8f, 0.6f, 0.0f};

    float localDir[3] = {};
    PinnedNail_EncodeTriangleHit(v0, v1, v2, rayDir, localDir);

    float pos0[3] = {};
    float dir0[3] = {};
    PinnedNail_EvalTriangleHit(v0, v1, v2, bary, localDir, pos0, dir0);

    const float translate[3] = {120.0f, -45.0f, 32.0f};
    float       rv0[3], rv1[3], rv2[3];
    TransformPointRigid(v0, translate, 90.0f, 35.0f, rv0);
    TransformPointRigid(v1, translate, 90.0f, 35.0f, rv1);
    TransformPointRigid(v2, translate, 90.0f, 35.0f, rv2);

    float posR[3] = {};
    float dirR[3] = {};
    PinnedNail_EvalTriangleHit(rv0, rv1, rv2, bary, localDir, posR, dirR);

    float expectedPosR[3], expectedDirR[3];
    TransformPointRigid(pos0, translate, 90.0f, 35.0f, expectedPosR);
    RotateDirRigid(dir0, 90.0f, 35.0f, expectedDirR);

    Check(Near3(posR, expectedPosR), "triangle attachment point is invariant under rigid translation/yaw/pitch");
    Check(Near3(dirR, expectedDirR), "triangle local direction rotates consistently with deformed triangle frame");

    // Stretched morph vertex keeps finite direction & exact interior barycentric position.
    const float mv2[3] = {3.0f, 2.0f, 18.0f};
    float       posM[3] = {};
    float       dirM[3] = {};
    PinnedNail_EvalTriangleHit(v0, v1, mv2, bary, localDir, posM, dirM);
    const float dirLen = std::sqrt(dirM[0] * dirM[0] + dirM[1] * dirM[1] + dirM[2] * dirM[2]);
    Check(Near(dirLen, 1.0f, 1e-4f), "morphed triangle produces normalized nail direction");
    Check(Near(posM[2], 0.25f * 18.0f, 1e-4f), "morphed triangle interpolates Z position via barycentrics");
}

void TestBuildSpikeTransformEmbedding ()
{
    pinned_spike_bounds_t bounds = {};
    bounds.minRawX = 0.0f;
    bounds.maxRawX = 10.0f;
    bounds.scale[0] = 1.2f;
    bounds.scale[1] = 1.0f;
    bounds.scale[2] = 1.0f;
    bounds.scaleOrigin[0] = -4.0f; // total world length = 12.0 units

    pinned_spike_pose_t pose = {};
    pose.hitPos[0] = 50.0f;
    pose.hitPos[1] = 20.0f;
    pose.hitPos[2] = 10.0f;
    pose.forwardDir[0] = 0.0f;
    pose.forwardDir[1] = 1.0f;
    pose.forwardDir[2] = 0.0f;
    pose.rollRadians = 0.7f;
    pose.embedFrac = 0.50f;
    pose.lengthScale = 1.0f;

    QrTransform xf = {};
    PinnedNail_BuildSpikeTransform(&bounds, &pose, &xf);

    float tailWorld[3], tipWorld[3];
    TransformRawLocalX(xf, bounds.minRawX, tailWorld);
    TransformRawLocalX(xf, bounds.maxRawX, tipWorld);

    // Along F=(0,1,0), L=12, embed=0.5: tail at Y=50? Wait: hitPos.y = 20 => tail Y=14, tip Y=26.
    Check(Near(tipWorld[0], 50.0f) && Near(tipWorld[1], 26.0f) && Near(tipWorld[2], 10.0f),
          "spike tip embeds 50% (6 units past hitPos along forwardDir)");
    Check(Near(tailWorld[0], 50.0f) && Near(tailWorld[1], 14.0f) && Near(tailWorld[2], 10.0f),
          "spike tail protrudes 50% (6 units before hitPos along forwardDir)");

    // Shrink near end of lifetime -> both endpoints contract onto hitPos.
    pose.lengthScale = 0.02f;
    PinnedNail_BuildSpikeTransform(&bounds, &pose, &xf);
    TransformRawLocalX(xf, bounds.minRawX, tailWorld);
    TransformRawLocalX(xf, bounds.maxRawX, tipWorld);
    Check(Near3(tailWorld, pose.hitPos, 0.2f) && Near3(tipWorld, pose.hitPos, 0.2f),
          "spike contracts cleanly toward impact hole when lengthScale -> 0");
}

void TestBrushLocalRoundTripAndDoorTrack ()
{
    const float doorOrig0[3] = {100.0f, 200.0f, 40.0f};
    const float doorAng0[3] = {0.0f, 90.0f, 15.0f};
    const float worldPos0[3] = {112.0f, 195.0f, 48.0f};
    const float invLen = 1.0f / std::sqrt(1.0f + 0.25f);
    const float worldDir0[3] = {invLen, -0.5f * invLen, 0.0f};

    float localPos[3] = {};
    float localDir[3] = {};
    PinnedNail_WorldToBrushLocal(doorOrig0, doorAng0, worldPos0, worldDir0, localPos, localDir);

    float roundPos[3] = {};
    float roundDir[3] = {};
    PinnedNail_BrushLocalToWorld(doorOrig0, doorAng0, localPos, localDir, roundPos, roundDir);
    Check(Near3(roundPos, worldPos0), "brush world->local->world position round-trips exactly");
    Check(Near3(roundDir, worldDir0), "brush world->local->world direction round-trips exactly");

    // Translate brush door upward (+64 Z) and rotate yaw (+90 -> +180) with zero roll.
    const float rotOrig0[3] = {10.0f, 20.0f, 30.0f};
    const float rotAng0[3] = {0.0f, 0.0f, 0.0f};
    const float nailOnDoor[3] = {15.0f, 20.0f, 30.0f}; // +5 along door +X
    const float nailDir0[3] = {1.0f, 0.0f, 0.0f};

    PinnedNail_WorldToBrushLocal(rotOrig0, rotAng0, nailOnDoor, nailDir0, localPos, localDir);

    const float rotOrig1[3] = {10.0f, 20.0f, 94.0f}; // door moved +64 Z
    const float rotAng1[3] = {0.0f, 90.0f, 0.0f};  // door rotated +90 deg yaw (+X -> +Y)
    float       trackedPos[3] = {};
    float       trackedDir[3] = {};
    PinnedNail_BrushLocalToWorld(rotOrig1, rotAng1, localPos, localDir, trackedPos, trackedDir);

    const float expectedPos1[3] = {10.0f, 25.0f, 94.0f};
    const float expectedDir1[3] = {0.0f, 1.0f, 0.0f};
    Check(Near3(trackedPos, expectedPos1), "brush-attached nail moves and rotates with moving door");
    Check(Near3(trackedDir, expectedDir1), "brush-attached nail direction rotates with rotating door");
}

void TestBrushDecalFrameOrthonormality ()
{
    const float orig0[3] = {50.0f, -20.0f, 12.0f};
    const float ang0[3] = {15.0f, 30.0f, 0.0f};
    const float pos0[3] = {56.0f, -18.0f, 20.0f};
    const float norm0[3] = {0.0f, 0.0f, 1.0f};
    const float tan0[3] = {1.0f, 0.0f, 0.0f};

    float localPos[3] = {};
    float localNorm[3] = {};
    float localTan[3] = {};
    float unusedPos[3] = {};
    PinnedNail_WorldToBrushLocal(orig0, ang0, pos0, norm0, localPos, localNorm);
    PinnedNail_WorldToBrushLocal(orig0, ang0, pos0, tan0, unusedPos, localTan);

    const float orig1[3] = {90.0f, 40.0f, 36.0f};
    const float ang1[3] = {15.0f, 120.0f, 0.0f};
    float       worldPos[3] = {};
    float       worldNorm[3] = {};
    float       rawTan[3] = {};
    PinnedNail_BrushLocalToWorld(orig1, ang1, localPos, localNorm, worldPos, worldNorm);
    PinnedNail_BrushLocalToWorld(orig1, ang1, localPos, localTan, unusedPos, rawTan);

    const float proj = rawTan[0] * worldNorm[0] + rawTan[1] * worldNorm[1] + rawTan[2] * worldNorm[2];
    float       orthTan[3] = {
        rawTan[0] - proj * worldNorm[0],
        rawTan[1] - proj * worldNorm[1],
        rawTan[2] - proj * worldNorm[2],
    };
    const float nLen = std::sqrt(worldNorm[0] * worldNorm[0] + worldNorm[1] * worldNorm[1] + worldNorm[2] * worldNorm[2]);
    const float tLen = std::sqrt(orthTan[0] * orthTan[0] + orthTan[1] * orthTan[1] + orthTan[2] * orthTan[2]);
    orthTan[0] /= tLen;
    orthTan[1] /= tLen;
    orthTan[2] /= tLen;

    const float dotNT = orthTan[0] * worldNorm[0] + orthTan[1] * worldNorm[1] + orthTan[2] * worldNorm[2];
    Check(Near(nLen, 1.0f, 1e-5f) && Near(tLen, 1.0f, 1e-5f) && std::fabs(dotNT) < 1e-5f,
          "reconstructed decal normal and tangent stay unit-length and orthogonal");

    const float expectedNorm[3] = {0.0f, 0.0f, 1.0f};
    const float expectedTan[3] = {0.0f, 1.0f, 0.0f};
    Check(Near3(worldNorm, expectedNorm), "rotated brush decal normal stays locked to brush face");
    Check(Near3(orthTan, expectedTan), "rotated brush decal tangent rotates +90 deg in yaw with brush");
}

void TestSeveredRagdollNullVertsGuard ()
{
    pinned_ragdoll_ref_t ref = {};
    ref.i0 = 0u;
    ref.i1 = 1u;
    ref.i2 = 2u;
    ref.bary[0] = 0.25f;
    ref.bary[1] = 0.50f;
    ref.bary[2] = 0.25f;
    ref.localDir[2] = 1.0f;

    QrTransform xf = {};
    xf.matrix[0][0] = 1.0f;
    xf.matrix[1][1] = 1.0f;
    xf.matrix[2][2] = 1.0f;
    xf.matrix[0][3] = 100.0f;

    float pos[3] = {};
    float dir[3] = {};
    Check(PinnedNail_EvalRagdollPose(&ref, 3u, nullptr, &xf, pos, dir) == 0,
          "severed ragdoll null vertices safely rejected");

    QrVertex tri[3] = {};
    tri[1].position[0] = 4.0f;
    tri[2].position[1] = 4.0f;
    pinned_ragdoll_ref_t badRef = ref;
    badRef.i2 = 5u;
    Check(PinnedNail_EvalRagdollPose(&badRef, 3u, tri, &xf, pos, dir) == 0,
          "out-of-range ragdoll vertex index safely rejected");

    Check(PinnedNail_EvalRagdollPose(&ref, 3u, tri, &xf, pos, dir) == 1,
          "valid ragdoll vertices evaluate pinned nail pose");
    const float expectedPos[3] = {102.0f, 1.0f, 0.0f};
    const float expectedDir[3] = {0.0f, 0.0f, 1.0f};
    Check(Near3(pos, expectedPos) && Near3(dir, expectedDir),
          "pinned nail position and direction follow ragdoll transform");
}

void TestTriangleFrameAndRagdollFrameForBloodDecals ()
{
    // Both winding orders must produce an outward surface normal opposing the incoming ray direction.
    const float v0[3] = {0.0f, -6.0f, 0.0f};
    const float v1[3] = {0.0f,  6.0f, 0.0f};
    const float v2[3] = {0.0f,  0.0f, 10.0f};
    const float bary[3] = {0.3f, 0.4f, 0.3f};
    const float incomingDir[3] = {0.8f, 0.0f, 0.6f}; // traveling +X, should give normal pointing toward -X

    float localDirFwd[3] = {};
    float localDirRev[3] = {};
    PinnedNail_EncodeTriangleHit(v0, v1, v2, incomingDir, localDirFwd);
    PinnedNail_EncodeTriangleHit(v0, v2, v1, incomingDir, localDirRev);

    for (uint32_t rot = 0u; rot < 4u; rot++)
    {
        float pos[3] = {}, dir[3] = {}, nrmF[3] = {}, tanF[3] = {};
        float posR[3] = {}, dirR[3] = {}, nrmR[3] = {}, tanR[3] = {};
        PinnedNail_EvalTriangleFrame(v0, v1, v2, bary, localDirFwd, rot, pos, dir, nrmF, tanF);
        PinnedNail_EvalTriangleFrame(v0, v2, v1, bary, localDirRev, rot, posR, dirR, nrmR, tanR);

        Check(nrmF[0] < -0.99f && nrmR[0] < -0.99f,
              "triangle decal normal always opposes incoming projectile regardless of winding");
        const float dotNT = nrmF[0] * tanF[0] + nrmF[1] * tanF[1] + nrmF[2] * tanF[2];
        const float tanLen = std::sqrt(tanF[0] * tanF[0] + tanF[1] * tanF[1] + tanF[2] * tanF[2]);
        Check(std::fabs(dotNT) < 1e-4f && Near(tanLen, 1.0f, 1e-4f),
              "triangle decal tangent stays unit-length and orthogonal to surface normal");
    }

    // Rigid transform invariance on PinnedNail_EvalRagdollFrame (normal + tangent rotate consistently)
    QrTransform ragXf = {};
    ragXf.matrix[0][0] = 0.0f;
    ragXf.matrix[0][1] = -1.0f; // +90 deg yaw: (-1,0,0) -> (0,-1,0)
    ragXf.matrix[1][0] = 1.0f;
    ragXf.matrix[1][1] = 0.0f;
    ragXf.matrix[2][2] = 1.0f;
    ragXf.matrix[0][3] = 48.0f;
    ragXf.matrix[1][3] = -16.0f;

    QrVertex verts[3] = {};
    for (int i = 0; i < 3; i++)
    {
        const float *src = (i == 0) ? v0 : ((i == 1) ? v1 : v2);
        verts[i].position[0] = src[0];
        verts[i].position[1] = src[1];
        verts[i].position[2] = src[2];
    }

    pinned_ragdoll_ref_t ref = {};
    ref.i0 = 0u;
    ref.i1 = 1u;
    ref.i2 = 2u;
    ref.bary[0] = bary[0];
    ref.bary[1] = bary[1];
    ref.bary[2] = bary[2];
    ref.localDir[0] = localDirFwd[0];
    ref.localDir[1] = localDirFwd[1];
    ref.localDir[2] = localDirFwd[2];

    float rPos[3] = {}, rDir[3] = {}, rNrm[3] = {}, rTan[3] = {};
    Check(PinnedNail_EvalRagdollFrame(&ref, 3u, verts, &ragXf, 1u, rPos, rDir, rNrm, rTan) == 1,
          "PinnedNail_EvalRagdollFrame evaluates world frame on transformed ragdoll vertices");
    Check(rNrm[1] < -0.99f && std::fabs(rNrm[0]) < 1e-4f,
          "ragdoll decal normal rotates with ragdoll transform");
    Check(PinnedNail_EvalRagdollFrame(&ref, 3u, nullptr, &ragXf, 0u, rPos, rDir, rNrm, rTan) == 0 &&
              PinnedNail_EvalRagdollFrame(&ref, 2u, verts, &ragXf, 0u, rPos, rDir, rNrm, rTan) == 0,
          "PinnedNail_EvalRagdollFrame rejects null or out-of-range vertex buffers");
}

} // namespace

int main ()
{
    TestRayEntryPicksFrontFace();
    TestClosestTriangleSnapAndReject();
    TestTriangleFrameInvarianceAndMorph();
    TestBuildSpikeTransformEmbedding();
    TestBrushLocalRoundTripAndDoorTrack();
    TestBrushDecalFrameOrthonormality();
    TestSeveredRagdollNullVertsGuard();
    TestTriangleFrameAndRagdollFrameForBloodDecals();

    if (g_failures != 0)
    {
        std::cerr << g_failures << " pinned nails test(s) failed\n";
        return 1;
    }

    std::cout << "pinned_nails_tests: all tests passed\n";
    return 0;
}
