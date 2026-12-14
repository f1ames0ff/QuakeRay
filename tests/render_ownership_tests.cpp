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
// 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
//

#include "rt_render_ownership.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{

void Require(bool cond, const char *msg)
{
    if (!cond)
    {
        throw std::runtime_error(msg);
    }
}

void TestEffectiveEntityAngles()
{
    const float original[3] = {50.0f, 120.0f, -15.0f};
    float       raw[3] = {original[0], original[1], original[2]};
    float       out_view[3] = {};
    float       out_other[3] = {};

    RT_ResolveEffectiveEntityAngles(raw, 1, out_view);
    RT_ResolveEffectiveEntityAngles(raw, 0, out_other);

    // Input must remain unmodified even across repeated calls.
    for (int i = 0; i < 3; ++i)
    {
        Require(raw[i] == original[i], "RT_ResolveEffectiveEntityAngles mutated input angles");
        Require(out_other[i] == original[i], "non-view entity angles altered");
    }

    Require(std::fabs(out_view[0] - 15.0f) < 1e-5f, "view entity pitch must scale by 0.3");
    Require(out_view[1] == original[1] && out_view[2] == original[2], "yaw/roll altered for view entity");
}

void TestPointerDedupAndWraparound()
{
    constexpr uint32_t kCap = 64u;
    const void        *keys[kCap] = {};
    uint32_t           stamps[kCap] = {};
    rt_ptr_dedup_t     dedup = {};

    Require(RT_PtrDedupInit(&dedup, keys, stamps, 15u) == 0, "non-pow2 capacity must be rejected");
    Require(RT_PtrDedupInit(&dedup, keys, stamps, kCap) == 1, "pow2 init failed");

    int a = 1, b = 2, c = 3;
    Require(RT_PtrDedupTryInsert(&dedup, nullptr) == 0, "null pointer must be rejected");
    Require(RT_PtrDedupTryInsert(&dedup, &a) == 1, "first insert a");
    Require(RT_PtrDedupTryInsert(&dedup, &b) == 1, "first insert b");
    Require(RT_PtrDedupTryInsert(&dedup, &a) == 0, "duplicate a must be rejected");
    Require(RT_PtrDedupTryInsert(&dedup, &c) == 1, "first insert c");
    Require(RT_PtrDedupTryInsert(&dedup, &b) == 0, "duplicate b must be rejected");

    RT_PtrDedupReset(&dedup);
    Require(RT_PtrDedupTryInsert(&dedup, &a) == 1, "a must re-insert after reset");
    Require(RT_PtrDedupTryInsert(&dedup, &a) == 0, "duplicate a after reset must be rejected");

    // Force generation wraparound (UINT32_MAX -> 0 -> 1 clearing stamps).
    dedup.generation = UINT32_MAX;
    RT_PtrDedupReset(&dedup);
    Require(dedup.generation == 1u, "wrapped generation must reset to 1");
    Require(RT_PtrDedupTryInsert(&dedup, &a) == 1, "a must insert cleanly after wraparound");
    Require(RT_PtrDedupTryInsert(&dedup, &b) == 1, "b must insert cleanly after wraparound");
}

struct TestParticle
{
    int   id;
    float die;
    float vel;
};

int IsTestParticleAlive(const void *elem, void *user_ctx)
{
    const auto *p = static_cast<const TestParticle *>(elem);
    const float now = *static_cast<const float *>(user_ctx);
    return p->die >= now ? 1 : 0;
}

void TestFlatParticlesAndCompaction()
{
    constexpr int            kCap = 4;
    std::vector<TestParticle> pool(kCap);
    int                      count = 0;
    int                      evict_cursor = 0;

    for (int i = 0; i < kCap; ++i)
    {
        const int slot = RT_ParticleAllocSlot(&count, &evict_cursor, kCap);
        Require(slot == i, "initial fill must be sequential");
        pool[slot] = TestParticle{i + 1, (i % 2 == 0) ? 10.0f : 1.0f, static_cast<float>(i)};
    }
    Require(count == kCap, "pool must be full");

    // Overflow evicts slots 0, 1 cyclically.
    const int s0 = RT_ParticleAllocSlot(&count, &evict_cursor, kCap);
    const int s1 = RT_ParticleAllocSlot(&count, &evict_cursor, kCap);
    Require(s0 == 0 && s1 == 1 && count == kCap, "overflow must wrap cyclically");
    pool[s0] = TestParticle{101, 20.0f, 10.0f};
    pool[s1] = TestParticle{102, 2.0f, 11.0f};

    // Compact with time = 5.0 -> survivors in order: id 101 (die 20), id 3 (die 10).
    float now = 5.0f;
    count = RT_CompactFlatElements(pool.data(), sizeof(TestParticle), count, IsTestParticleAlive, &now);
    RT_ParticleAdjustCursorAfterCompact(&evict_cursor, count);

    Require(count == 2, "expected 2 surviving particles");
    Require(pool[0].id == 101 && pool[1].id == 3, "compaction must preserve order");
    Require(evict_cursor == 0, "cursor >= new_count must reset to 0");
}

struct SimEntity
{
    int      active;
    int      attached;
    int      effects_rand_count;
    uint32_t modelflags;
    float    origin;
};

uint32_t NextLcg(uint32_t *state)
{
    *state = (*state * 1664525u) + 1013904223u;
    return *state;
}

static std::vector<SimEntity> BuildTestEntities(int count)
{
    std::vector<SimEntity> out(count);
    for (int i = 1; i < count; ++i)
    {
        out[i] = SimEntity{
            (i % 5 != 0) ? 1 : 0,
            (i % 7 == 0) ? 1 : 0,
            (i % 3) + ((i % 11 == 0) ? 1 : 0),
            static_cast<uint32_t>(i & 7),
            static_cast<float>(i) * 1.5f,
        };
    }
    return out;
}

static void RunSequentialRelink(std::vector<SimEntity> &seq,
                                std::vector<int> &visedicts,
                                std::vector<uint32_t> &rolls)
{
    uint32_t rng = 0x12345678u;
    for (int i = 1; i < static_cast<int>(seq.size()); ++i)
    {
        if (!seq[i].active)
            continue;
        seq[i].origin += 2.0f;
        if (seq[i].attached && (i % 14 == 0))
            continue;
        for (int r = 0; r < seq[i].effects_rand_count; ++r)
            rolls.push_back(NextLcg(&rng));
        visedicts.push_back(i);
    }
}

static void RunTwoPhaseRelink(std::vector<SimEntity> &two_phase,
                              std::vector<int> &visedicts,
                              std::vector<uint32_t> &rolls)
{
    struct SliceResult
    {
        int   state; // 0 skip, 1 active, 2 attach
        float origin;
    };
    const int                kEntities = static_cast<int>(two_phase.size());
    std::vector<SliceResult> results(kEntities);
    constexpr int            kWorkers = 4;
    std::vector<std::thread> workers;
    const int                chunk = (kEntities - 1 + kWorkers - 1) / kWorkers;

    for (int w = 0; w < kWorkers; ++w)
    {
        const int begin = 1 + w * chunk;
        const int end = std::min(begin + chunk, kEntities);
        workers.emplace_back([begin, end, &two_phase, &results]() {
            for (int i = begin; i < end; ++i)
            {
                if (!two_phase[i].active)
                {
                    results[i] = SliceResult{0, 0.0f};
                    continue;
                }
                two_phase[i].origin += 2.0f;
                results[i] = SliceResult{two_phase[i].attached ? 2 : 1, two_phase[i].origin};
            }
        });
    }
    for (auto &t : workers)
    {
        t.join();
    }

    uint32_t rng = 0x12345678u;
    for (int i = 1; i < kEntities; ++i)
    {
        if (results[i].state == 0)
            continue;
        if (results[i].state == 2 && (i % 14 == 0))
            continue;
        for (int r = 0; r < two_phase[i].effects_rand_count; ++r)
            rolls.push_back(NextLcg(&rng));
        visedicts.push_back(i);
    }
}

void TestTwoPhaseRelinkDeterminism()
{
    constexpr int         kEntities = 128;
    std::vector<SimEntity> seq = BuildTestEntities(kEntities);
    std::vector<SimEntity> two_phase = seq;

    std::vector<int>      seq_visedicts;
    std::vector<uint32_t> seq_rolls;
    RunSequentialRelink(seq, seq_visedicts, seq_rolls);

    std::vector<int>      tp_visedicts;
    std::vector<uint32_t> tp_rolls;
    RunTwoPhaseRelink(two_phase, tp_visedicts, tp_rolls);

    Require(seq_visedicts == tp_visedicts, "two-phase visedicts order diverged");
    Require(seq_rolls == tp_rolls, "two-phase PRNG sequence diverged");
}

} // namespace

int main()
{
    try
    {
        TestEffectiveEntityAngles();
        TestPointerDedupAndWraparound();
        TestFlatParticlesAndCompaction();
        TestTwoPhaseRelinkDeterminism();
        std::printf("render_ownership_tests: ALL PASSED\n");
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::fprintf(stderr, "render_ownership_tests FAILED: %s\n", ex.what());
        return 1;
    }
}
