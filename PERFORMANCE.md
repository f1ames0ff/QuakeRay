# Agent performance evidence index

Use [ARCHITECTURE.md](ARCHITECTURE.md) to navigate from a counter to its producer/backend entry point. This file separates measured results from architectural facts and unverified leads. Do not begin a repository-wide search or an optimization before selecting the relevant scenario and binary.

**Evidence date:** 2026-10-08. **Source map:** `7a14d0fe`, inherited by `perf/architecture`. These identify the sections authored at that point, not the whole file: later sections carry their own date, branch/revision and binary identity where they begin, so this file no longer has a single global evidence identity. No new game run was performed to create the 2026-10-08 sections of this index. Numbers below are read from the retained per-frame captures, not from the example scenarios in the task or from overlay maxima.

## Targets and current status

| Output / preset | Target | Frame budget |
| --- | ---: | ---: |
| 3840x2160 / FSR Balanced (`rt_upscale_fsr31 3`) | Stable 60 FPS | 16.67 ms |
| 3840x2160 / FSR Quality (`rt_upscale_fsr31 2`) | Stable 45 FPS | 22.22 ms |

The audited maximum-quality preset is [tests/perf/qr_audit_max.cfg](tests/perf/qr_audit_max.cfg), with volumetric sky Low (`rt_sky_clouds_quality 0`). Particles/FTE, smoke, enhanced models, viewmodel, GI level 2, NEE 2, reflection/refraction depth 8, denoising and glass effects remain enabled. Main captures use `rt_stats 0`, uncapped host FPS, FIFO and read-only `vid_maxframelatency 1`, so their FPS is the paced display cadence rather than an uncapped submission rate. Artistic strengths are the recorded preset values, not arbitrary slider maxima. The runner [sets/validates 4K and the effective preset](tests/perf/run_stress.ps1#L345).

**Status (2026-10-14, Release, GI medium — the four-step ladder's medium, a quarter-resolution grid with two bounces):** the Fuma balanced point holds a 60.8-66 FPS mean (15.2-16.5 ms) with 1-22% of intervals over the 16.67 ms budget, and Bogbottom holds a 60.3-60.5 FPS mean (16.5-16.6 ms, p95 ~17.1 ms) after the vertex-preprocessing work below (its mover active in every verified capture); both remain mean-level passes, not yet stable-60 (Bogbottom's p99 is ~17.4 ms). At the audited maximum-quality preset (GI ultra, balanced) separate captures from the same campaign measure 50.4 / 45.8 FPS. The resolution-scaling section below shows the GPU as the frame's limiter at every tested point; the entity campaign's "about 37 / 24 FPS" reading was the Debug era and remains under "Controlled entity improvements" for provenance. Supplied saves are stress points, not all-map or long-gameplay coverage.

## Bogbottom regression check (2026-10-24)

The historical result above was reproduced with its original identity: Release, `qr_ad_swamp.sav`
SHA `9318AE31…`, `maps/ad_swampy.bsp`, 3840x2160 FSR Balanced, `qr_audit_max.cfg`, `rt_gi_level 1`,
volumetric clouds Low, `rt_dtal_groups 0` and `rt_dtal_spacing 128`. The current `r_tasks` command no
longer exists because the render frame always runs as a task graph. The runner now closes the menu
after loading the save and waits for the RHI map-load marker instead of the obsolete
`demo(s) in loop` message.

Current Release binary SHA `CC4EEA7F…` and asset SHA `24F7E3CA…` measured 55.2 FPS (18.11 ms mean,
p95 19.42, p99 23.36). A preceding equivalent point with the profile's spacing 32 measured
55.1 / 54.3 FPS (18.16 / 18.43 ms). Dynamic BLAS recreations were zero throughout, so the old
9-FPS collapse was the stale `rt_brush_persistent 0` / `rt_dyn_blas_sorted 0` configuration, not
the SDK split or the Debug/Release label.

The remaining gap is GPU-bound in the cloud pass: with clouds enabled, `gpu.frame` was 17.44 ms and
`gpu.clouds` 2.62 ms; disabling only clouds produced 62.0 FPS, 16.12 ms mean and `gpu.frame`
14.61 ms. The setup buckets stayed at the historical scale (`setup_tlas` 2.14 ms,
`setup_preproc` 0.89 ms). Captures:
`build/Release/audit-current-release-historical-exact-*`,
`build/Release/audit-current-release-menu-closed-*`, and
`build/Release/audit-current-release-historical-no-clouds-*`.

The owner then made that historical policy the engine standard: `rt_dtal_groups 0`,
`rt_dtal_spacing 128`, `r_fteparticles 0`, plus read-only `rt_enable_pvs 0`, `sv_novis 1`,
`rt_restir 0`, `rt_nee_samples 2`, `rt_restir_candidates 8` and `rt_reflrefr_depth 8`.
`vid_vsync` defaults to `1` (Adaptive, `VK_PRESENT_MODE_FIFO_RELAXED_KHR`) and
`vid_maxframelatency` is a read-only `1`; `fov 90`
remains standard. Captures made before this pacing change used vsync off and are not directly
comparable with the current honest-mode FPS. A historical full
Release capture with no cvar overrides except `rt_gi_level 1` measured 54.8 FPS (18.24 ms mean,
p95 20.92, p99 23.58), with the same effective profile and no BLAS recreations. Capture:
`build/Release/audit-standard-profile-release-*`.

## Resolution scaling and the 60-FPS target (2026-10-14)

Release binary, revision `e1cee587`, clean working tree; acceptance settings with `rt_gi_level 1`
(the four-step ladder's medium: a quarter-resolution grid with two bounces), 5 s warmup + 10 s capture, `-StatsLevel 3`, `vid_fullscreen 0` and vsync off
(`tests/perf/run_stress.ps1`). One runner invocation per point; the FSR preset changes the render
resolution at the fixed 3840x2160 output, and the pixel share is `(1 / divisor)^2` with the
helper's divisors ([RenderResolutionHelper.h](renderer/Source/RenderResolutionHelper.h#L205)):
quality 1.5, balanced 1.7, performance 2.0, ultra performance 3.0. Balanced has three samples,
quality and ultra two, performance one; cells are the exact means of the per-sample summary values.

| FSR preset (render share of 4K) | Fuma FPS | Fuma interval | Bogbottom FPS | Bogbottom interval |
| --- | ---: | ---: | ---: | ---: |
| Quality (44.4%) | 48.4 | 20.66 ms | 45.6 | 21.92 ms |
| Balanced (34.6%) | 60.8 | 16.43 ms | 52.8 | 18.94 ms |
| Performance (25.0%) | 74.2 | 13.47 ms | 64.6 | 15.49 ms |
| Ultra Performance (11.1%) | 105.8 | 9.45 ms | 73.2 | 13.66 ms |

An unweighted least-squares fit of the interval against the pixel share over the four point means
is linear - Fuma `interval ≈ 5.5 + 33.2·p` ms (R² 0.99), Bogbottom `≈ 10.2 + 25.3·p` ms (R² 0.96) -
with residuals under 1.1 ms. The fit's intercept is the resolution-independent part; the host frame
outside `SCR_UpdateScreen` measures ≈5.8 ms on Fuma and ≈8.6 ms on Bogbottom across the sweep
(derived as interval − `cpu.frame_ms`). The fitted intercepts are extrapolations of the four
measured points, not a zero-resolution frame, and need not equal the host term. The GPU snapshot
holds 90-96% of the interval from Quality to Performance, 94% for Fuma at the 1280x720 render, and
77% for Bogbottom there, where its fixed cost becomes visible; the total interval still scales with
the pixel share at every tested point, so the GPU stays the frame's limiter - what is flat is the
host term, not the frame. Captures: the completed `build/Release/audit-sc-*` runs (each with
`summary.json` and a verified focus gate; 2026-10-14).

The merged DTAL defaults (`rt_dtal_groups 1`, `rt_dtal_spacing 8`, `rt_dtal_maxgroups 2048`) were
measured for the first time against the disabled and the legacy spacing-128 arms at the same point
(three samples each): Fuma 60.8 / 58.8 / 59.7 FPS and Bogbottom 52.8 / 52.4 / 50.3 FPS for
groups-off / groups-on at spacing 128 / the merged default. The default costs 1.9% on Fuma and
4.7% on Bogbottom at this point (Bogbottom `clusters` 0.20 → 0.32 ms, `gpu.frame` +0.8 ms); the
witness lines `rt_dtal_groups=1 rt_dtal_spacing=8 rt_dtal_maxgroups=2048` are in the
`audit-dt-*` bench logs.

**Follow-up (2026-10-14, evening): the setup bucket decomposed, Bogbottom at 60.** Three new GPU
pass timers split the setup bucket (`setup_blas` / `setup_tlas` / `setup_preproc`), and the dynamic
vertex preprocessing now dispatches 64 contiguous geometry chunks per instance instead of one
workgroup per instance: Bogbottom's `setup_preproc` fell from 2.11 to 0.89 ms, its balanced point
from 52.8 to 60.3-60.5 FPS (16.5-16.6 ms, p95 ~17.1, 0-2 intervals >19 ms in ~630 frames), and
Fuma's to 64-66 FPS with `setup_preproc` 0.61; the remaining setup work is the dynamic BLAS builds
and vertex-data copies inside `setup_tlas` (2.1 ms on Bogbottom, 1.4 on Fuma). The BLAS refit
switch (`rt_dyn_blas_update`, default `0`) shows in the same timers: on, it saves about 0.5 ms of
the bucket but stalls the frame's GPU-fence wait on 10-16% of frames, a net loss on this driver.
Captures: `build/Release/audit-fin-*`, `audit-vp-*`, `audit-rf-*` (GI medium, balanced, movers
active where noted).

## Measurement contract

| Quantity | What it actually measures | Source / constraint |
| --- | --- | --- |
| `interval_ms`, FPS, p95/p99 | Screen-end to screen-end intervals; FPS = `1000 / mean(interval_ms)`. Includes work and waits between completed screen frames. The first partial interval is zero and excluded. | [`RT_Prof_FrameEnd`](Quake/gl_vidsdl.c#L853), [`summarize`](tests/perf/analyze_stress.py#L55). |
| `scr_showfps` / `QrFrameStats.fpsX10` | Completed presentation rate over a 500 ms fence window when per-image presentation fences are available; otherwise renderer FPS. Fence status is polled non-blockingly and never paces rendering. | [`PollPresentFences`](renderer/Source/Swapchain.cpp#L481), [`SCR_DrawFPS`](Quake/gl_screen.c#L567). |
| `host_interval_ms` | Unclamped host frame interval, distinct from simulation-scaled time. | [Raw host time assignment](Quake/host.c#L751), [sample field](Quake/gl_vidsdl.c#L886). |
| `cpu.frame_ms` | Inclusive `SCR_UpdateScreen` wall time, including begin-frame waits and backend calls. **Not** the whole host frame, input, server, audio or all particle simulation. | [Screen bracket](Quake/gl_screen.c#L1160), [post-screen work](Quake/host.c#L1019). |
| `cpu.begin_ms` | Wall time of `qrStartFrame` inside the begin-rendering task: the wait on the in-flight frame fence and frame-slot preparation. Image acquisition and its present wait are a separate task. | [Begin task](Quake/gl_vidsdl.c#L3395), [BeginFrame](renderer/Source/VulkanDevice.cpp#L256). |
| Quake CPU slots | Sum of calls to a slot in each captured frame. Parents contain children. `ents` is the opaque pass; entity-type slots also count the alpha pass. Fine-grained upload slots can also be invoked by world/weapon producers. | [Slot accumulator](Quake/gl_vidsdl.c#L561), [entity dispatch](Quake/gl_rmain.c#L797), [frame accumulation](Quake/gl_vidsdl.c#L581). |
| `cpu.viewmodel_ms` / `cpu.vm_draw_ms` | Inclusive task versus narrower weapon/debug draw. Task includes entity/world-model lights, teleports and cluster publication. | [`R_DrawViewModelTask`](Quake/gl_rmain.c#L1265). Neither is a GPU weapon timer. |
| `cpu.qrDrawFrame_ms` / `cpu.draw.*` | Inclusive renderer call versus its CPU phases. It now includes scene recording before the present boundary and the residual join with an acquisition that may already be in flight. Entity geometry API preparation occurs earlier; `RHI_setup` contains several setup operations, not AS work alone. | [End task](Quake/gl_vidsdl.c#L4247), [RHI setup recording](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L834). |
| `gpu.frame_ms` / `gpu.*` | Asynchronously completed timestamp-query snapshots for the timed NVRHI command list. Query results come from a reused frame slot, not the CPU sample's synchronized present latency. The separately submitted legacy Vulkan list, acquire/display pacing and scanout are not this timer's full scope. The `setup` section is split into `setup_blas` (the static BLAS sync), `setup_tlas` (the instance synthesis, the dynamic BLAS builds and the vertex-data copies) and `setup_preproc` (the dynamic-normal pass). | [Read/poll queries](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L496), [frame-query bounds](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L662), [legacy submission](renderer/Source/VulkanDevice.cpp#L1133). |
| `rt_stats 3` / statistics dumps | CPU/GPU inspection overlay and reporting-window aggregates. Quake slot maxima are per invocation in a window, not whole-frame percentiles; sequential entity chunks can differ from benchmark frame totals. | [`RT_Prof_End`](Quake/gl_vidsdl.c#L780), [`RT_Prof_Update`](Quake/gl_vidsdl.c#L1216), [GUI](Quake/rt_stats_gui.c). |
| `cpu.window_id`, `cpu.window_frames`, `cpu.renderer_samples` | Reporting-window identity, completed-frame denominator and available renderer CPU samples. Repeated window IDs are repeated snapshots, not new publications. These fields belong to statistics dumps, not the per-frame benchmark CSV. | [Window lifecycle](shared/rt_prof_window.h), `RT_StatsRecordWrite`; `run_stress.ps1 -StatsLevel 3` checks advancing complete windows. |
| `calls_geometry`, `calls_raster`, `calls_lights` | Geometry/raster/light API call counts recorded with the frame. Useful workload checks, not triangle counts or standalone cost attribution. | [CSV serialization](Quake/gl_vidsdl.c#L1322), [geometry API counter](renderer/Source/VulkanDevice.cpp#L1604). |

`rt_bench` enables CPU and GPU-pass collection while `rt_stats 0` avoids the overlay and per-ray statistics flag: [debug flags](Quake/gl_vidsdl.c#L3975), [CPU enable](Quake/gl_vidsdl.c#L4026). Benchmark samples are buffered; CSV writes happen [at reporting](Quake/gl_vidsdl.c#L1595), not once per measured frame.

Do not sum CPU and GPU frame times, add nested slots, assign `compose` entirely to particles, or derive an "unknown CPU" value by subtracting overlapping counters. **Unattributed/unknown:** dedicated input/server/audio/CPU-GUI costs, per-entity GPU costs and the internal staging/metadata/AS split not separately instrumented here. `cpu.wait_ms` is a task-join timer, not total GPU waiting.

### PR gate: Debug vs Release

Standing Debug/Release gate before every PR: build Debug and run CTest, then build Release
(`.\build_win.ps1 Release`) and run one matched capture per save on both binaries with identical
settings (4K, FSR Balanced, Medium) through `tests/perf/run_stress.ps1`, retrying a capture when the
focus gate rejects it on this shared machine.

Result on the stage-2.3 tree: swamp Debug 38.6 FPS / 25.90 ms (p95 27.69) vs Release 43.2 FPS /
23.15 ms (p95 26.40); Fuma Debug 51.7 FPS / 19.33 ms (p95 24.47) vs Release 54.3 FPS / 18.40 ms
(p95 19.22). Both saves remain below 60 FPS at the acceptance profile, matching the known GPU-bound
state. The full trail is in [docs/fuma-cpu-optimization-plan.md](docs/fuma-cpu-optimization-plan.md).

## Scenarios and binary identities

Hardware reported by the B0 console capture: **Ryzen 9 7950X, Radeon RX 9070 XT, AMD 26.8.1, Vulkan 1.4.349**. Engine version 0.31.0. All captures and verification builds below are **Debug**.

| Scenario | Supplied save | Map | Save SHA256 |
| --- | --- | --- | --- |
| Fuma | `qr_fuma_start.sav` | `maps/ad_tfuma.bsp` | `27D2992C64A14332E1804C139580778A7AB595C86F28FD1C39289BDF4ECC3326` |
| AD hub | `qr_ad_start.sav` | `maps/start.bsp` | `A1FCE672F441BE2938A9D9D717868A25CB87E83230552BDD23CE8F6A3BDFEE88` |
| Bogbottom | `qr_gpu_heavy.sav` | `maps/ad_swampy.bsp` | `07CE5BB16B6498521AEF63951F46AEAA3E9785255B3CD3099624DC2631BA6427` |

The name `qr_gpu_heavy` is not evidence that Bogbottom is GPU-bound: its measured CPU preparation dominates these captures. Matching AD PAK/material/light assets are required; a save name alone is not a reproducible scenario. The Bogbottom save was replaced with the synced revision on 2026-10-09; captures before that recorded `F9C09773…` under the same name. Match the manifest's asset hash, never the name alone.

| ID | Source / role | Executable SHA256 |
| --- | --- | --- |
| B0 | Initial repeated audit baseline on `feff66d5` + GPU-test fix + basic audit instrumentation. Manifest records `1d7c0ddc` **with dirty profiling files**; instrumentation was subsequently committed as `393323cf`. Do not call this a clean master binary. | `F046D7361EC4702D8A39982AD9F4F54396A3004A78F9A69F2E76EDA3DEB2A317` |
| C0 | Detailed entity-profile control, code captured by `2ece9b9f`; no transform/SIMD change. Local `build/entity-profile-binaries/control.exe`. | `5F1ABE72D851DF877DBC07F458FD58D4050225FF069A468C937354900991379B` |
| C1 | Exact brush-transform reuse, `adc3cd32`, `perf/entity-transform-reuse`. Local `transform-only.exe`. | `1E4FC2CD5D6CDD140ED7C939E91B9491BCA43E7BB73450FB6A0B9E6EB45148BE` |
| C2 | C1 + SIMD bounds (`8b4c0664`, cherry-pick of `d419e38a`), documented by `7a14d0fe`, `perf/entity-cpu-combined`; inherited by this branch. Local `combined.exe`. | `A7D9F5657EF3918D1E31CED8299876EA6EC6DE981C3CD74FB661DF120B26269F` |

B0 engine pack SHA256: `3121CCC6419109E1CCE19087328C8E9C9BA262709DDF3F613A0B07861CF65208`. The controlled C0/C1/C2 integration campaign uses `360D3E586C3C77E8B416C6E643319E6CD0F093010899E7763937897FE6770CEB`. The earlier transform-only campaign has a different pack hash; its pairs were checked separately. **Manifest `Revision` alone cannot identify a swapped executable**; use executable and asset hashes plus working changes and effective settings.

## B0 repeated baseline

Two live runs per save/preset, **8-second warmup + 10-second capture**, particles and sound enabled, `rt_stats 0`. Each table cell is the **median of the two per-run summaries**; with two runs this is their arithmetic midpoint. P95/p99 columns are medians of per-run percentiles, **not** pooled-frame percentiles. CPU/GPU cells are medians of per-run means. Raw locations and filename rules are in [capture index](#capture-index).

| Scenario / preset | FPS | Mean interval | CPU screen mean | GPU snapshot mean | p95 | p99 | Intervals over target |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Fuma / Balanced | 31.52 | 31.73 ms | 30.18 ms | 20.72 ms | 33.24 ms | 35.19 ms | 100% |
| Fuma / Quality | 31.86 | 31.39 ms | 29.91 ms | 23.21 ms | 32.93 ms | 35.44 ms | 100% |
| AD hub / Balanced | 48.97 | 20.42 ms | 19.95 ms | 17.50 ms | 24.32 ms | 25.19 ms | 100% |
| AD hub / Quality | 43.86 | 22.80 ms | 22.28 ms | 21.47 ms | 28.43 ms | 32.82 ms | 42.97% |
| Bogbottom / Balanced | 20.52 | 48.72 ms | 46.43 ms | 20.74 ms | 49.91 ms | 53.43 ms | 100% |
| Bogbottom / Quality | 20.56 | 48.63 ms | 46.33 ms | 23.73 ms | 49.69 ms | 50.33 ms | 100% |

### B0 CPU routing breakdown

Balanced, milliseconds; the same two-run aggregation. Indented/type/subphase rows overlap their parents. Counter scopes and real functions are indexed in [ARCHITECTURE.md](ARCHITECTURE.md#subsystem-index).

Note (2026-10-11): the `cpu.mark_ms` rows below predate the parallel marking path. With the default `r_parallelmark 1` the slot is the summed CPU of the per-chunk mark invocations, and `cpu.chain_ms`/`cpu.efrags_ms` are nonzero (per-texture chain slices and the serial efrag pass). Steady frames now chain only the consumed textures - the ones the sky, water and animated passes read - and the chain slot therefore sums that subset; frames with a static-submit or world-light-recollect window, and `r_showtris`, keep the full set, and `rs_brushpolys` reflects the same subset in steady frames. Compare those slots only within one binary.

Note (2026-10-11): `ents c0`..`ents c5` nest inside `ents` and split the opaque entity stage by `NUM_ENTITIES_CBX` chunk, so their per-window maxima identify the slowest chunk rather than the summed work (acceptance profile: swamp chunk means 2.1-4.8 ms with the slowest at 4.8 against a 5.9 ms post-begin graph, Fuma 1.1-2.8 ms). A compile-time assert ties the slot range to `NUM_ENTITIES_CBX`.

| Counter | Fuma | AD hub | Bogbottom |
| --- | ---: | ---: | ---: |
| `cpu.mark_ms` | 2.18 | 0.70 | 3.99 |
| `cpu.world_ms` | <0.01 | <0.01 | <0.01 |
| `cpu.sky_ms` (also water / animation) | 0.85 | 0.39 | 1.25 |
| `cpu.ents_ms` (opaque) | **16.79** | 3.86 | **29.55** |
| `cpu.ents_alias_ms` (both passes) | 5.34 | 1.94 | 13.27 |
| `cpu.ents_brush_ms` (both passes) | 12.02 | 1.89 | 16.66 |
| `cpu.alpha_ms` | 0.84 | 0.08 | 0.56 |
| `cpu.particles_ms` | 3.48 | **8.41** | 3.77 |
| `cpu.viewmodel_ms` (inclusive) | 0.159 | **2.357** | 0.096 |
| `cpu.vm_draw_ms` (weapon / debug draw only) | **0.027** | **0.017** | **0.017** |
| `cpu.clusters_ms` (cluster pipeline; before 2026-10-10 inside the viewmodel task; since the sliced publication the resolve+commit wall is separate as `cpu.clust_publish_ms`, 0.45-0.47 ms dump upper-median on AD start task-mode copy frames, see `perf/stage0/cluster-publication-2026-10-10.md`) | 0.069 | **2.170** | 0.047 |
| `cpu.qrDrawFrame_ms` | 5.62 | 3.78 | 6.91 |
| `cpu.draw.RHI_setup_ms` (inside renderer) | 3.27 | 1.71 | 4.47 |
| `cpu.draw.slot_wait_ms` | 0.002 | 0.001 | 0.003 |
| `cpu.draw.present_ms` | 0.208 | 0.112 | 0.227 |

Observed priorities: entity preparation on Fuma/Bogbottom; particles and cluster publication in the hub. The supplied saves **do not reproduce a 30 ms weapon-only CPU draw**. Tiny RHI slot-wait values do not rule out unmeasured begin-frame acquire/fence waits.

### B0 GPU routing breakdown

Balanced GPU timestamp snapshots, milliseconds. These are backend pass buckets, not world/particle/viewmodel attribution.

| Counter | Fuma | AD hub | Bogbottom |
| --- | ---: | ---: | ---: |
| `gpu.frame_ms` | 20.72 | 17.50 | 20.74 |
| `gpu.setup_ms` (copies / AS / preprocessing) | 4.03 | 1.97 | 6.43 |
| `gpu.clouds_ms` | 0.65 | 0.54 | 0.67 |
| `gpu.sky_ms` | 0.17 | 0.15 | 0.17 |
| `gpu.primary_ms` | 0.92 | 0.76 | 0.86 |
| `gpu.godrays_ms` (includes its shadow-map work) | 0.28 | 0.23 | 0.28 |
| `gpu.reflrefr_ms` | 0.15 | 0.19 | 0.51 |
| `gpu.gradient_ms` | 1.03 | 1.14 | 0.29 |
| `gpu.direct_ms` | 3.02 | 3.13 | 1.89 |
| `gpu.indirect_ms` | **6.77** | **5.58** | **6.37** |
| `gpu.compose_ms` (also raster particles / smoke / alpha, bloom) | 2.50 | 2.64 | 2.01 |
| `gpu.upscale_ms` | 0.83 | 0.80 | 0.87 |
| `gpu.post_ms` | 0.28 | 0.27 | 0.30 |
| `gpu.ui_ms` | 0.008 | 0.008 | 0.009 |
| `gpu.present_ms` (fullscreen draw) | 0.040 | 0.037 | 0.032 |

`decals`, `reflgodr` and `postui` were zero in these Balanced summaries. Standalone GPU **world / viewmodel / all-shadows** times are **unknown**: those counters do not exist at this snapshot; the particle branch (`calm-eagle`, not part of these captures) adds a dedicated `particles` pass timer (`gpu.particles_ms`) and the `rays.particle` counter. The measured GPU means already exceed 16.67 ms, so CPU improvements alone cannot establish the 60-FPS target. GPU shading experiments remain a separate, deferred priority.

## Controlled entity improvements

**Do not use B0 as the paired control for C2.** C0 adds fine-grained timers and has more profiling overhead; its entity totals are higher than B0. The following comparisons use newly captured full controls after deployment, with matching effective settings and every recorded asset/save hash within each pair. They use **8-second warmup + 6-second live capture**, one save/preset per invocation.

| Scenario / preset | C0 FPS → C2 FPS | Mean interval | Opaque entities | p95 interval |
| --- | ---: | ---: | ---: | ---: |
| Fuma / Balanced | 29.64 → **37.18** | 33.74 → 26.90 ms | 18.44 → **12.63 ms** | 34.97 → 28.09 ms |
| Bogbottom / Balanced | 19.58 → **23.89** | 51.06 → 41.87 ms | 31.60 → **22.62 ms** | 52.33 → 42.90 ms |
| Fuma / Quality | 29.76 → **37.46** | 33.61 → 26.70 ms | 18.62 → **12.59 ms** | 34.69 → 27.88 ms |

C2 Balanced repeats: Fuma **37.55 FPS / 12.65 ms entities**; Bogbottom **23.89 FPS / 22.82 ms entities**. First paired Balanced observations show 25.4% / 22.0% higher FPS, not an all-map guarantee. C2 has not been compared on AD hub, Bogbottom Quality or long transition/gameplay routes.

Independent contributions, measured on their respective controlled arms:

| Change | Concrete mechanism / code | Measured evidence |
| --- | --- | --- |
| C1: brush transform reuse | [`RT_GetBrushModelMatrix`](Quake/r_world.c#L857) retains the exact last entity/origin/angle matrix per thread; misses use unchanged arithmetic. | Fuma packing matrix slot **3.71 → 0.53 ms**; Bogbottom **4.14 → 0.62 ms** in the transform-only campaign. [Report](docs/entity-transform-reuse-performance.md). |
| C2: SIMD bounds on C1 | [`Scene::Upload`](renderer/Source/Scene.cpp#L95) → [`AccumulateGeometryBounds`](renderer/Source/GeometryBounds.h#L52); same vertices, finite/range rules and operation order, scalar fallback. | C1 → C2 Bogbottom alias uploads **8.44 → 4.47 ms**, brush uploads **3.81 → 2.84 ms**; Fuma alias **3.46 → 1.80 ms**, brush **2.86 → 2.02 ms**. [Integration report](docs/entity-cpu-combined-performance.md), [SIMD semantics/tests](docs/scene-bounds-performance.md). |

Both changes passed the full Debug CTest suite, **5/5**, including scalar-reference bounds checks, transform-cache tests and cloud/post-effects GPU smoke tests. Transform-copy correctness and input invalidation are tested; Fuma screenshots provide a visual smoke check, not pixel-identical temporal validation. No visibility deletion, quality preset reduction, particle/cluster rewrite, geometry persistence or GPU-shading change is part of C2. Neither solution was merged into master during this campaign.

## Merged-master pose gate (2026-10-09)

First per-frame capture on the merged tree (`b4269845`): Debug `quakeray.exe` SHA256
`D0D27C09161CC7B148D09624733B9640B69FBF69BEFB0FA6BC6FEA4FF663DE1B`, engine pack
`034CBC93986E3CC64EB2D0793E3B16730696AC8CEE7532F4A685D4F1430ADB1D`, balanced preset
(`qr_audit_max.cfg`, FSR Balanced, 3840x2160 windowed, particles/FTE on, `rt_stats 0`), one
Bogbottom run, 8 s warmup + 6 s capture; capture
`build/Debug/audit-pose-gate-manual-20261009-101307`. Result: 19.8 FPS, mean 50.53 ms, p95 58.65 ms,
p99 63.72 ms. CPU means: `frame` 47.13, `ents` 25.59 (alias 11.60, brush 15.28), `alias_pose` 2.79
(p50 2.72, p95 3.36, max 4.36, every frame above 1.5), `alias_upload` 4.94, `alias_lights` 1.00,
`particles` 4.29, `qrDrawFrame` 8.03; `gpu.frame` 25.38. Alias pose preparation is the measured gate
for the multithreading workstream and matches the C2 order of magnitude.

Runner note: the strict analyzer (`393323cf`) rejects captures where the startup main menu is still
up (`key_game=0`, frozen `client_time`); `run_stress.ps1` sent Escape after the save-loaded marker
and before warmup (`18b6005e`) - later removed: Escape toggles the menu, so the presses could leave
a capture behind it, and the save path now reloads with no menu keys at all (2026-10-14). The
pose-gate capture above predates that change and came from an equivalent local script. After the change and the Bogbottom save sync, runner captures are
`build/Debug/audit-esc-fix-20261009-114605-52d1c1` (exe `B01F8831…`, revision `bd559b6a`, old save,
23.3 FPS / mean 42.96 / `alias_pose` 2.38) and
`build/Debug/audit-pose-gate-0313b-20261009-131828-c4873b` (exe `01852035…`, revision `664b3ac7`,
synced save `07CE5BB1…`; 25.8 FPS, mean 38.73 ms, p95 39.78, `alias_pose` 2.24; focus verified,
completed). The analyzer also rejects manual contamination: `audit-pose-gate-0313-20261009-131150-b7d6cc`
was rejected because a typed console `restart` executed mid-capture and spawned a second map,
resetting the measured state. Do not interact with the live window during a capture.

Black-load workaround (staged sequence, `426d2e07`): the fixture loads the save once and marks
`QR_LOADED0`; the runner waits 2 s, triggers `restart` (F8, `QR_RESTART`), waits 2 s, triggers the
reload (F9, `QR_RELOAD`), and the save then runs; the Escape presses the sequence used to send after
the reload were removed on 2026-10-14 (Escape toggles the menu and could leave a capture behind it).
An immediate restart in the
same command block did not cure the intermittent partial-load bug: the map must be loaded before the
restart, so the waits are real wall time, not frames. Historical variants: in-block sequence
(`audit-pose-gate-0313d-…`, 25.6 FPS / mean 39.07) and restart without reload (22.3 / 44.93).
Staged-sequence captures: `audit-seq-check-serial-20261009-141242-bc8451`,
`audit-render-tasks-fix2-20261009-141316-215209`, `audit-render-tasks-fix3-20261009-141434-2389f2`.

Clean set on the load → restart → load runner (synced saves, exe `01852035…`, revision `92c79365`,
balanced preset, 8 s warmup + 6 s capture):

| Scenario | Capture | FPS | mean ms | p95 ms | `alias_pose` ms |
| --- | --- | ---: | ---: | ---: | ---: |
| Fuma | `build/Debug/audit-clean-fuma-20261009-133342-e997c2` | 36.0 | 27.82 | 31.48 | 1.08 |
| AD hub | `build/Debug/audit-clean-ad-20261009-133404-e03797` | 42.7 | 23.41 | 32.21 | 0.26 |
| Bogbottom | `build/Debug/audit-clean-heavy-20261009-133426-c640d1` | 25.3 | 39.52 | 44.05 | 2.34 |

Task-graph enablement (branch `perf/render-tasks`): the `SCR_UpdateScreen` task path is real again
(guard decoupled from the unimplemented `r_gpulightmapupdate`; at that time `r_tasks` still
defaulted `0` — it now defaults `1`, owner decision 2026-10-11, with `0` deprecated). Paired
same-binary runs with the staged sequence:

| Scenario | Serial | Tasks (`r_tasks 1`) |
| --- | --- | --- |
| Fuma | 35.1 FPS / mean 28.49 ms | 50.0 / 20.00 |
| AD hub | 44.6 / 22.41 | 47.6 / 21.01 |
| Bogbottom | 25.3 / 39.48 | 33.6 / 29.76 |

`cpu.wait_ms` is nonzero only under tasks (the main thread's join wait); per-slot sums accumulate
worker wall times across parallel tasks and can exceed the frame interval, so do not compare `ents`
totals across modes. The only recorded tasks-on crash is `audit-render-tasks-diag2-…` (`0xC0000374`);
after the frame-start ordering edges, thread-local scratches, the geometry-upload mutex and the
profiler/light-registry lock coverage landed, the recorded runs completed without corruption.
Coverage limits: Debug, one repeat per scenario (two for Bogbottom); the WER crash dump was not
analyzed; the serial path's added uncontended lock cost is unmeasured; the black-world workaround is
the staged restart, not the task graph.

Fresh-spawn scenario `qr_swampy_start` (`map ad_swampy`, no save; the Bogbottom save intermittently
triggers the black-world load bug) and the FSR scaling check on it (tasks on unless noted):

| FSR mode (`rt_upscale_fsr31`) | FPS | interval mean ms | `cpu.frame` ms | `cpu.wait` ms | `gpu.frame` ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Quality (2) | 27.8 | 35.93 | 33.79 | 33.79 | 26.86 |
| Balanced (3) | 29.4 | 34.02 | 31.95 | 31.95 | 23.96 |
| Performance (4) | 30.2 | 33.16 | 31.21 | 31.20 | 20.79 |
| Ultra (5) | 29.5 | 33.86 | 31.93 | 31.93 | 14.98 |
| Balanced, serial control | 22.5 | 44.53 | 42.39 | 0.0 | 23.94 |

The GPU time scales with the upscale factor (26.9 → 15.0 ms), but the frame does not: the main thread
is blocked in the join (`wait` ≈ `frame`) and the task DAG's wall time stays at ~31–34 ms in every
mode, so the frame is CPU-bound at the 4K targets. Reaching 45 FPS at FSR Quality (22.2 ms) and
linear FSR scaling requires cutting the CPU critical path below the per-mode GPU time; the component
targets are in the CPU priorities table. Captures: `audit-scale-q-bog-…`, `audit-spawn-bog2-…`,
`audit-scale-p-bog-…`, `audit-scale-u-bog-…`, `audit-scale-s-bog-…`.

FSR Quality on/off (tasks vs serial, same binary), with repeats (tasks): Fuma 35.9 → 41.7/42.1/40.7 FPS
(27.84 → 23.97/23.73/24.54 ms), `gpu.frame` ≈ 22.1–22.7 ms — the frame sits at the GPU balance point;
AD hub 41.2 → 41.6/41.5/42.3 (24.28 → 24.03/24.10/23.64), `gpu.frame` ≈ 21.9–22.0 ms — same balance
point; Bogbottom fresh spawn 22.7 → 27.8/30.9/31.5 (44.06 → 35.93/32.37/31.70), `gpu.frame` ≈
26.9–28.1 ms — 45 FPS at Quality there needs GPU-side reduction as well, and its run-to-run spread
reaches ~4 ms. Captures: `audit-q-*`, `audit-final-*`. A 25 s capture on the Bogbottom fresh spawn
(tasks, Quality) holds 31.3 FPS / mean 31.99 ms, p95 34.51 — matching the 6 s repeats.

End-task review fixes (branch `perf/render-tasks` on top of `f9711ea7`: the end task is joined in
`_Host_Frame` before `Cbuf_Execute`, its draw-frame cost and renderer stats are merged into the
sample of its own frame by serial, the brush caches are per-thread and the bench report releases
the profiler lock before I/O). Same-binary fresh-spawn pair (Balanced): 22.3 FPS / mean 44.78 ms
serial vs 26.8 / 37.26 ms tasks; the tasks
capture attributes `qrDrawFrame` to 225/225 frames (avg 9.32 ms) and the serial control to 188/188
(7.10 ms), `dropped=0` in both, focus verified. Captures:
`audit-pe-final-serial-20261009-155044-a78f40`,
`audit-pe-final-tasks-20261009-155024-c7fec8`.

Second review round (same branch, exe `B7C69FA8…`): the end task is joined in `_Host_Frame` before
the frame handles any input (key events and the menus mutate render cvars outside `Cbuf_Execute`),
the profiler window waits for every frame it covers, the brush and buried-answer caches are
per-thread and the bench report hands the run to exactly one caller. Same-binary fresh-spawn pair
(Balanced): 21.7 FPS / mean 46.07 ms serial vs 28.0 / 35.66 ms tasks; both captures attribute
`qrDrawFrame` to every frame (236/236 tasks, avg 8.95 ms; 182/182 serial, avg 7.39 ms), `dropped=0`,
focus verified. A control with `rt_end_task_delay_ms 30` (tasks) adds the delay to the frame
(65.61 ms) and completes with the same attribution (129/129, avg 8.96 ms) — the boundary check: the
input phase asserts the end task is not running. Captures:
`audit-review2-serial-20261009-162730-c3684b`, `audit-review2-tasks-20261009-162707-796c38`,
`audit-review2-delay-20261009-162751-72fc90`.

Follow-up on the profiler window (same branch, exe `5709F64D…`): the wait is booked when the end
task is submitted and released when it reports, so an early report cannot leave it stuck, and the
window is published from the frame-start join, where every frame of the window has reported. Both
cases were exercised with `rt_stats 3` captures whose dump profile columns are filled on every
sample: tasks (35.70 ms mean, 40/40 samples, `qrDrawFrame` 8.75 ms average) and tasks with
`rt_end_task_delay_ms 30` (67.50 ms, 37/37 samples, 8.92 ms) — in the delayed run every frame's end
task provably outlives the frame-end update, so every publication happens at a join. Captures:
`audit-review3-stats-20261009-164835-f59510`, `audit-review3-statsdelay-20261009-164856-50dd49`.

Those review-round captures remain historical throughput/readout observations: filled dump columns
did not establish atomic result publication or correct first-window activation. The split pending/data
transaction and activation reset were subsequently replaced by the shared production window component.

Final window-lifecycle verification on top of `d361af64` (Debug exe
`1ED2CC40EB8FD27058F43B7E444E9C54BA8DFF9FE1430855BA801E5DA16AF2E2`):
`RT_ProfWindowRecordEnd` writes the full result before releasing pending under the same lock;
`RT_ProfWindowBeginFrame` applies mode changes before submission, after joining the previous end task.
`prof_window_tests` covers real component transactions, a paused concurrent writer/publisher, both
completion orders, several frames per window and disable/re-enable. Twenty repetitions passed, as
did the full Debug CTest suite (8/8).

All runs below use the save-free `qr_swampy_start` scenario, Balanced, `rt_stats 3`, 5 s warmup and
8 s capture. Cold activation uses `-EnableStatsAfterWarmup`, so profiling stays off while loading
and warming up and is enabled in the already loaded game at the capture-start command.

| Capture | Mode | Mean interval ms | Distinct published windows | First observed window frames / renderer samples |
| --- | --- | ---: | ---: | ---: |
| `audit-polish-window-normal-20261009-171930-d92ac8` | Tasks, profiler enabled before warmup | 35.72 | 39 | 6 / 6 (window 27) |
| `audit-polish-window-cold-delay-20261009-171951-4fb168` | Tasks, cold activation, 30 ms end-task delay | 67.15 | 35 | 4 / 4 (window 1) |
| `audit-polish-window-cold-serial-20261009-172011-a2b9b4` | Serial, cold activation | 45.34 | 37 | 5 / 5 (window 1) |

The runner checked every observed published window for a positive draw-frame average and equal
completed-frame/result counts, not just nonempty columns. All three captures passed those checks
and recorded `FocusLosses=0`. QuakeRay MCP reads the added window-identity/count columns as
reporting-window metrics; imported artifacts still do not carry MCP-verified provenance.

## Dynamic BLAS reuse re-validated on the merged task graph (2026-10-09)

The accepted sequential change on `perf/rhi-dyn-blas-clean` @ `dc89557a` (persistent descriptor and
shape scratch plus handle reuse while each dynamic build fits its create-time envelope) was
re-validated after the merge of `origin/master` `0c04f86f` (task graph, engine 0.40.0). Its
pre-merge serial acceptance (Fuma outer `RHI_setup` -0.646 ms, frame mean -0.946 ms, +1.36 FPS;
Bogbottom and fresh spawn neutral; Fuma Quality smoke -0.724 ms) is recorded in
`stage5-rhi-setup-report.md` on `perf/rhi-dyn-blas-reuse`.

Same-binary paired captures: staged runner, Balanced, 8 s warmup + 6 s capture, one save per
invocation, ABBA order, `cpu.wait_ms` used to confirm the effective mode. Control =
`perf/run-stress-capture-fixes` @ `9d7a6804` (engine sources byte-equal to master, exe `5374A9CB…`);
candidate = clean @ `dc89557a` (exe `910D42E8…`), same `id1/qray.pkz` per arm.

| Scenario | Arm | Control mean/p95 ms (FPS) | Clean mean/p95 ms (FPS) | Frame delta |
| --- | --- | --- | --- | ---: |
| Fuma | `r_tasks 0` | 27.51/28.48 (36.4); 27.47/28.33 (36.4) | 27.07/28.92 (36.9); 26.93/28.93 (37.1) | -0.49 ms |
| Fuma | `r_tasks 1` | 20.04/22.78 (49.9); 20.72/24.20 (48.3) | 20.15/23.06 (49.6); 20.01/22.72 (50.0) | -0.30 ms, inside spread |
| Bogbottom | `r_tasks 0` | 41.04/42.10 (24.4); 40.97/42.17 (24.4) | 40.58/41.82 (24.6); 40.53/41.61 (24.7) | -0.45 ms, `RHI_setup` neutral |
| Bogbottom | `r_tasks 1` | 31.59/32.46 (31.7); 31.78/33.82 (31.5) | 31.56/32.50 (31.7); 32.09/36.62 (31.2) | +0.14 ms |

Outer `RHI_setup` means: Fuma serial 3.14/3.11 control vs 2.57/2.71 clean; Fuma tasks 3.40/3.50 vs
3.36/3.40; Bogbottom serial 4.19/4.19 vs 4.10/4.15; Bogbottom tasks 5.59/5.55 vs 5.54/5.56. The
serial Fuma reduction reproduces the pre-merge result; under `r_tasks 1` it does not separate from
the control, and no frame-level difference is resolvable. Percentiles in the tables are the
higher-order statistic over `interval_ms` (first partial frame excluded).

Mechanism, from the diagnostics twin `perf/rhi-dyn-blas-reuse` @ `3b5a18ec` (exe `FCD31349…`,
`rhi_setup_diag` window bound by `bench_active`): handle recreations are 0.27-0.52 per
benchmark-window frame in serial but chronic under `r_tasks 1` - 2.00 per benchmark-window frame on
both scenarios (load/ramp frames excluded), with `dyn_create_ms`
1.02 (Fuma) / 1.45-1.49 (Bogbottom), i.e. most of the task-mode `RHI_setup` increase. The per-index
fit predicate cannot match across frames because the order of dynamic geometry inside a filter
follows task completion order; the diagnostics-only branch with the older equality predicate also
shows 2.00 recreations per benchmark-window frame under tasks (its serial ~1.3 figure comes from a
trailing diagnostic window because that CSV predates the `bench_active` binding), so the churn is
task-graph-driven, not specific to the envelope predicate. An order-insensitive create-time envelope
(or a different reuse policy) is the
recommended next bounded candidate in `docs/multithreading-integration.md` on `perf/rhi-dyn-blas-reuse` @ `58a7c19c` (the file is not present on this branch); its upside is bounded by
the recreation cost, not assumed.

Captures: `build/Debug/audit-s5d-ctrl-*`, `audit-s5d-clean-*`, `audit-s5d-reuse-*`,
`audit-s5d-diag-*`; receipts and CTest logs under `build/Debug/audit-stage5d-*`. A third clean
Bogbottom tasks repeat (35.56 ms, `rhi` 5.94; identical exe/pack/checks) was uniformly elevated
across independent counters and is retained raw: with it the arm is 31.56/35.56/32.09 ms against
the control's 31.59/31.78, so no gain is claimed either way (median 32.09 vs 31.69).

### Extended coverage: AD hub and Quality (2026-10-10, `r_tasks 1`)

The step-1 scene/preset matrix was extended on separately rebuilt matched binaries: control
`9d7a6804` exe `EF499999…` / pack `9B52B09D…`, clean `6613e196` exe `8018D4B4…` / pack `EC2806C7…`,
same staged runner, 8 s warmup + 6 s capture, two accepted repeats per cell (Fuma and Bogbottom
Balanced are retained from the 2026-10-09 campaign).

| Cell, `r_tasks 1` | Control mean/p95 ms (FPS) | Clean mean/p95 ms (FPS) |
| --- | --- | --- |
| AD hub, Balanced | 20.55/35.16 (48.7); 19.43/24.38 (51.5) | 20.29/25.66 (49.3); 19.31/22.98 (51.8) |
| Fuma, Quality | 23.52/26.99 (42.5); 23.66/28.16 (42.3) | 23.63/27.23 (42.3); 23.57/26.88 (42.4) |
| AD hub, Quality | 24.03/34.38 (41.6); 24.36/39.81 (41.0) | 23.13/30.42 (43.2); 24.46/36.59 (40.9) |
| Bogbottom, Quality | 33.84/35.60 (29.5); 33.34/34.48 (30.0) | 34.52/39.09 (29.0); 33.57/37.20 (29.8) |

Every cell stays inside its observed spread; no cell separates the candidate from the control, and
the AD-family p95 tails show run-to-run sensitivity at these settings. One additional clean Fuma
Quality pair (25.99/25.52 ms, `RHI_setup` 4.12/4.11) was contaminated - out-of-family tail and
`RHI_setup` - and is retained raw rather than discarded; a same-binary rerun reproduced the
control-level 23.63/23.57 ms. Captures: `audit-s5d-ctrl2-*` and `audit-s5d-clean2-*`. The shared
machine was contended during this extension (another agent's campaign): invocations were retried
until the guard found a quiet window; every accepted capture passed the focus/sample checks.

Coverage after this extension: Fuma, AD hub and Bogbottom at Balanced and Quality with `r_tasks 1`,
same-binary paired control/candidate. Serial-mode parity beyond Fuma/Bogbottom Balanced, fresh
spawn, long gameplay and direct per-slice critical-path attribution remain open.

## Current CPU priorities

Use C2's Bogbottom Balanced capture for the next CPU investigation, not a stale pre-fix profile. These are **observed inclusive costs**, not predicted savings:

| Observed work | C2 cost | Functions to inspect | Unverified lead / smallest discriminating experiment |
| --- | ---: | --- | --- |
| Alias geometry APIs | 4.47 ms | [`R_DrawEnhancedModel`](Quake/r_alias.c#L627) → [`Scene::Upload`](renderer/Source/Scene.cpp#L95) → [`VertexCollector::AddGeometry`](renderer/Source/VertexCollector.cpp#L285) / [`WriteGeomInfo`](renderer/Source/GeomInfoManager.cpp#L313) | Separate remaining bounds/copy/metadata costs; record actual model surfaces and duplicated vertex bytes. Surface-local submission or invariant-attribute reuse helps only if those bytes dominate. Preserve indices, stable IDs and motion history. |
| RHI setup | 4.60 ms | [RHI setup bracket](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L666) → [`AppendDynamicSlot`](renderer/Source/RHI/RhiAccelStructs.cpp#L1336) / [`BuildTopLevel`](renderer/Source/RHI/RhiAccelStructs.cpp#L2108) | Split descriptor/shape preparation, copy/build recording and normal preprocessing. Persistent topology/refit is a hypothesis, not an enabled or proven solution; require deletion/opacity/animation/ownership invalidation. |
| Brush light styles | 3.12 ms | [`RT_PackSurfaceLightStyles`](Quake/r_world.c#L1053) → [`RT_SurfacePackLightStyles`](Quake/r_world.c#L1015) → [`RT_NearestStyledLightDistance`](Quake/gl_rlight.c#L742) | Measure cache hits/collisions and reach-query work; transform/light/settings changes versus cache eviction must be distinguished before designing reuse. |
| Other entity costs | Brush uploads 2.84 ms; alias posing 2.30 ms | [`RT_FlushBatch`](Quake/r_world.c#L1343), [`GetPoseVertices`](Quake/r_alias.c#L122) | Keep these separate from their parent entity/packing totals. The legacy brush light-marking chain was removed in the stage-2.3 cleanup (2026-10-11): its bits were zero at load and the frame counter never advanced, so nothing consumed it, and the historical ~0.045 ms observation no longer applies. |

**Workstream boundary, updated 2026-10-10:** the staged cluster pipeline (`renderer/Source/ClusterLightLists.*`, `LightManager` publication, `gl_rlight.c`/`gl_rmain.c` cluster calls) is edited by the particle workstream (`calm-eagle`) with the owner's approval; the 2026-10-08 note that put cluster implementation with `crisp-pixel-2` is superseded for this path. Further parallel edits to the same functions still need coordination. The staged-split measurements are in [perf/stage0/cluster-split-2026-10-10.md](perf/stage0/cluster-split-2026-10-10.md); `clusters` and `clust topup` changed meaning there (pipeline wall incl. the task wait; the top-up row is the merge-complete wall).

## Breakable props, instanced alias BLAS, and movable refit (2026-12-06)

Measured in Linux Debug (`x86_64` RADV, `3840x2160` borderless, FSR 3.1 Balanced, `qr_audit_max.cfg`, `rt_dyn_blas_update 0`, `rt_movable_blas_refit 1`, `rt_alias_instancing 1`) comparing untouched baseline against the branch binary:

- **`ad_tears_pots`** (AD pot/vase destruction + 3D debris bursts, 93 frames):
  - `interval_ms`: mean `22.039 → 20.524 ms`, p99 `38.762 → 24.399 ms`, max **`160.979 → 25.667 ms`** (`FPS 45.4 → 48.7`).
  - `cpu.frame_ms` max **`144.167 → 10.194 ms`**; `cpu.slot world` max `133.49 → 0.01 ms`.
  - `gpu.setup_blas_ms` max **`5.921 → 1.068 ms`** (p95 `0.000 ms`, mean `0.064 → 0.013 ms`).
  - `gpu.setup_tlas_ms`: mean `0.973 → 0.807 ms`, max `1.240 → 1.028 ms`.
  - `as.static`: `world_rebuilds=0`, `movable_rebuilds=0`, `tlas_recreations=0`, `instanced_meshes=88`, `instanced_instances_avg=356.16`.
- **`ad_swampy_brk`** (AD courtyard breakables + movable brushes, 104 frames):
  - `interval_ms`: max **`74.440 → 29.442 ms`** (`FPS 43.9 → 45.3`).
  - `gpu.setup_blas_ms`: mean **`0.193 → 0.040 ms`**, p50 **`0.188 → 0.038 ms`**, p99 **`0.275 → 0.049 ms`**, max `0.283 → 0.217 ms`.
  - `gpu.setup_tlas_ms`: mean `1.986 → 1.856 ms`, max `2.198 → 2.097 ms`.
  - `as.static`: `world_rebuilds=0`, `movable_rebuilds=0`, `movable_refits=208`, `tlas_recreations=0`, `instanced_meshes=182`, `instanced_instances_avg=422.33`.
- **`qr_fuma_start`** (600 frames): `60.2 → 60.2 FPS` (mean `16.621 → 16.622 ms`, max `22.522 → 22.132 ms`), `gpu.setup_blas_ms` mean **`0.175 → 0.037 ms`**, `gpu.setup_tlas_ms` mean `1.025 → 0.905 ms`, `world_rebuilds=0`, `movable_rebuilds=0`, `tlas_recreations=0`.
- **`qr_gpu_heavy`** (600 frames): `54.0 → 53.4 FPS` (`-1.1%`, mean `18.522 → 18.711 ms`, max `25.959 → 25.890 ms`), `gpu.setup_blas_ms` mean **`0.191 → 0.039 ms`**, max `0.279 → 0.057 ms`, `gpu.setup_tlas_ms` mean `2.017 → 1.886 ms`, `world_rebuilds=0`, `movable_rebuilds=0`, `tlas_recreations=0`.

Automated regression coverage: `qray_accel_struct_spike_tests` (CTest + `VK_LAYER_KHRONOS_validation`, covering monotonic peak headroom, double-buffered movable BLAS refit, resident instanced BLAS scaling to 60 instances, burst-quiet-burst retention, and post-reset rebuild) and `rt_alias_instancing_tests` (`Quake/rt_alias_instancing.h`). Note: live `quakeray` MCP server session was bound to the main repo checkout rather than this worktree, so worktree CSV verification used `python -B -m quakeray_mcp --root . --import-root build/linux-debug --inspect` alongside `tests/perf/analyze_stress.py`.

## Capture index

Raw captures are **local build artifacts, not tracked Git files**. The curated numbers and identities above remain in Git, but if raw data is absent in another checkout, obtain the archive or rerun only the required save/preset. Do not invent a missing capture or treat a narrative report as a new measurement.

### B0 archive

Local dataset root:

```text
C:/Users/f1am3d/.local/share/opencode/worktree/2754e1/drawframe-menu/build/Debug/audit-audit-baseline-20261008-093046-9d38b7/
```

`manifest.json` identifies executable/assets/settings intent. `qr_fuma_start-balanced-1.console.log:29-31` records hardware. For each save stem in the scenario table, preset `balanced|quality` and repeat `1|2`, open:

```text
<save>-<preset>-<repeat>.summary.json   per-run CPU/GPU means and interval percentiles
<save>-<preset>-<repeat>.frames.csv     individual frame/context/counter samples
<save>-<preset>-<repeat>.bench.log      effective settings and complete-sample metadata
<save>-<preset>-<repeat>.cfg            requested fixture
```

This is the historical 12-capture baseline, not permission to repeat its old long multi-save invocation. Current runners require one save/preset and a 300-second maximum invocation budget.

### C0 / C1 / C2 integration pairs

Links are relative to this worktree; each directory contains the same file types plus its own `manifest.json`. C1 controls here use the **same regenerated pack as C2**, unlike the earlier standalone C1 campaign.

| Scenario / preset | Full control C0 | Transform-only C1 | Combined C2 |
| --- | --- | --- | --- |
| Fuma / Balanced | [capture](build/Debug/audit-entity-combined-fuma-full-control-20261008-160133-3aa81d/) | [capture](build/Debug/audit-entity-combined-fuma-transform-control-20261008-160028-74743a/) | [capture](build/Debug/audit-entity-combined-fuma-20261008-160000-b1c91d/) |
| Bogbottom / Balanced | [capture](build/Debug/audit-entity-combined-bogbottom-full-control-20261008-160106-4f1ed7/) | [capture](build/Debug/audit-entity-combined-bogbottom-transform-control-20261008-155935-42af18/) | [capture](build/Debug/audit-entity-combined-bogbottom-20261008-155908-9396f0/) |
| Fuma / Quality | [capture](build/Debug/audit-entity-combined-fuma-quality-full-control-20261008-160316-a977c0/) | Not measured in this integration campaign | [capture](build/Debug/audit-entity-combined-fuma-quality-20261008-160249-e3c3b9/) |

C2 repeats: [Fuma Balanced](build/Debug/audit-entity-combined-fuma-repeat-20261008-160225-04cdd4/), [Bogbottom Balanced](build/Debug/audit-entity-combined-bogbottom-repeat-20261008-160200-738857/). Exact C1 standalone captures are indexed in [its report](docs/entity-transform-reuse-performance.md#controlled-runtime-results). Earlier [audit](docs/renderer-bottleneck-audit.md) and [entity profile](docs/entity-cpu-profile.md) documents are historical context; their line numbers/status checklists are not the canonical current map.

## Reproduction and update protocol

### MCP live verification after the ImGui fix

Subsequent integration verification exercised a no-op owned experiment at `e55982af`, with
independently initialized local dependencies and successful contained Debug build
(`job_727a9a30229645bb98cce5d8c530d57d`). Its two-arm Fuma suite
`job_9ad4d5533e294a5e82e0e682a0c87236` completed baseline then candidate with ownership released
between invocations. These short no-op observations are not an optimization claim.

Isolated menu A/A `job_f3860abe2ce743ab9449410fc243d5a7` completed and produced two PNGs;
their diagnostic pixel comparison was intentionally not classified as visual equivalence.
The research finding/search roundtrip retained the suite's two run IDs as an inconclusive
operator interpretation. A later receipt-matched Fuma control
`job_76c7a188be37419f89dd42ff9792adeb` verified retained provenance and was explicitly promoted
as `fuma_balanced_debug_control`; matched mean/p95 comparison was within the labeled 5% policy.
Visual/gameplay/validation statuses remain independent, not silently PASS.

On 2026-10-08 the approved Debug runtime and documented AD saves were available locally.
`job_074a7aa9047946e790edd4f60c292642` completed an 8-second warmup / 6-second Fuma Balanced
benchmark through the contained supervisor, with 34.80 FPS and 28.74 ms mean interval.
This is a tooling smoke observation, not a paired optimization result or new canonical control.

The AD-hub StatsLevel-3 capture initially hit the 16-bit ImGui draw-list assertion. The fix
from `3bc99d9b` was cherry-picked as `e55982af`; Debug deployment and all three CPU CTests,
including `gui_draw_tests`, passed. The repeated diagnostic job
`job_4e99860f7ead4dfbbef571911d01bfbe` succeeded with no assertion. Its overlay-enabled timings
are diagnostic only and must not be compared to StatsLevel-0 performance controls.

Raw evidence remains under `%LOCALAPPDATA%/QuakeRayMCP/acd0cbf5d5998a3e91a76882/jobs/<job-id>/runtime/`.
Failed jobs from missing assets, focus loss and console/instrumentation changes were retained
and rejected, not promoted to baselines. Binary/asset acceptance, long gameplay, visual
equivalence and the remaining MCP phases are not certified by these short verification runs.

Build and runner ownership now uses the shared
[machine guard](tests/perf/machine_guard.ps1). It defers when another owner is detected and
does not stop foreign processes. The MCP supervisor's runtime adapters work on private copied
runtime directories; source-runtime configs are not their recovery targets. Failed/canceled
builds require runtime/submodule review or a successful rebuild before MCP launches that
runtime. Real MCP capture acceptance is not established by fake-worker containment tests;
missing assets, workload identities or visual checks remain explicitly unverified. This
tooling update adds no performance measurements to the historical tables above.

1. Verify source branch, dirty files, executable SHA256, engine pack and matching mod/save hashes. Retained baseline PAK copies may be read-only hardlinks: never overwrite linked assets to prepare a candidate.
2. Check machine ownership before builds, GPU tests or game launch. Never run a second game, steal another run's focus, or stop another owner's process. If occupied, defer; no unbounded wait.
3. Build/deploy **Debug** with `build_win.ps1`, not only a plain CMake build. Run the applicable CPU/reference tests and, when ownership permits, GPU smoke tests.
4. Capture one save/preset per invocation; reload the same save, use live advancing simulation and warmup, keep focus, close the game before analysis. Maximum 300 seconds; the current runner allows at most two repeats.
5. Require matching effective settings and workload/assets between arms. Feature ablations, frozen scenes, low-resolution modes and `-StatsLevel 3` are labeled diagnostic controls, not target-quality results. Legacy `run_place.ps1` presets disable particles and are not this baseline.
6. Inspect `.frames.csv` and analyzer validity, not just FPS. The analyzer rejects dropped/nonfinite/incomplete/menu/paused/nonadvancing captures. [Screenshots occur after benchmark stop](tests/perf/run_stress.ps1#L308).
7. Preserve independent solution branches/binaries; compare against a compatible control, repeat/interleave, check image/gameplay behavior, then update this index with scope and remaining gaps.

```powershell
Get-Process quakeray, qray_* -ErrorAction SilentlyContinue
.\build_win.ps1 Debug -Tests -Parallel 12
ctest --test-dir build\Debug -C Debug --output-on-failure
.\tests\perf\run_stress.ps1 -Saves qr_gpu_heavy -Presets balanced -Warmup 8 -Seconds 6 -Repeats 1 -MaxRunSeconds 300 -Tag hypothesis-name
python tests/perf/analyze_stress.py build/Debug/audit-<tag>
```

The process check is a guard, not a command to ignore its output and continue building. `run_stress.ps1` also [waits/checks other owners](tests/perf/run_stress.ps1#L127). CPU capture-tool tests: [test_analyze_stress.py](tests/perf/test_analyze_stress.py), [test_stress_budget.ps1](tests/perf/test_stress_budget.ps1). Source/reference tests: [frame_timing_tests.cpp](tests/frame_timing_tests.cpp), [rt_lighting_tests.c](tests/rt_lighting_tests.c); GPU tests: [renderer/Tests](renderer/Tests/).

Index validation on 2026-10-08 reanalyzed all 12 B0 and 10 integration captures with the current analyzer and matched their stored summaries. The 126 documented baseline timing values and 24 controlled comparison values were checked against the stated aggregation/rounding rules; paired effective settings and every recorded asset/save hash matched. This was read-only evidence validation, not a new benchmark or GPU test run.

### Next-agent task packet

> Read ARCHITECTURE.md, PERFORMANCE.md and the chosen C2 capture. Do not survey the repository again unless the mapped route is insufficient. Form three bottleneck hypotheses with specific functions, counter scope, expected work-elimination mechanism, a falsifying observation and quality/lifetime risks. Pick the highest measured CPU opportunity, run the smallest discriminating experiment, then implement only a supported hypothesis on its own branch. Record binary/settings identities and per-frame before/after results. Do not claim 60/45 FPS or all-map coverage from these short saves.

## Phase 1.1 & Phase 1.2 Linux Debug 4K Evidence (2026-12-08)

- **Instrumentation additions:** `rt_stats` now presents a compact 6-tab HUD overlay (`Ctrl+Shift+Left`/`Right` or console toggle); `rt_bench` additionally logs `host.detail`, `cpu.critpath`, `gpu.subpass` (`compose_*`, `post_*`), and `churn.*` (`entities`, `world`, `lights`), plus optional `rt_upload_trace` mutex contention stats.
- **Conditions:** Linux Debug (`v0.71.1` post-merge, exe SHA-256 `C29B319570A2AAEE6442EA9EE148511D0DB23F79A966627DF7AECCA5B6B21BA8`, `id1/qray.pkz` `61CAB8E9691B294E02E7A92A5204EE91B8D2EFD8C04651CFE3D0366B51706F5C`), `tests/perf/run_stress.py`, `3840x2160 @ 144 Hz` (Phase 1.1 baseline was `165 Hz`), `--fullscreen 2`, `--preset balanced` (`rt_upscale_fsr31 3`), `--rt-profile medium`, `vid_vsync 1`, `vid_maxframelatency 1`, `--seconds 6`, `--warmup 4`, `--stats-level 0`, `--no-sound`, `FocusVerified=true`, `FocusLosses=0`, 0 Vulkan validation errors, `46/46` CTest passing:
  - `id1 / start`: **42.96 → 50.01 → 50.65 FPS** (`19.74 ms` mean, `cpu.frame_ms=1.49`, `gpu.frame_ms=19.54`; capture `audit-p12m_id1-20261208-053450-1ecf37`)
  - `ad / qr_fuma_start`: **44.88 → 44.88 → 55.28 FPS** (`18.09 ms` mean, `cpu.frame_ms=4.37`, `gpu.frame_ms=17.79`; capture `audit-p12m_fuma-20261208-053510-482516`)
  - `ad / qr_ad_swamp`: **30.53 → 30.14 → 51.12 FPS** (`19.56 ms` mean, `cpu.frame_ms=7.67`, `gpu.frame_ms=19.13`; capture `audit-p12m_swamp-20261208-053535-e1e323`)
  - `ad / qr_ad_dpsdrop_1`: **45.29 → 44.10 → 44.03 FPS** (`22.71 ms` mean, `cpu.frame_ms=4.19`, `gpu.frame_ms=22.41`, `calls_raster` `838.4 → 356.2`, `ents_sprite` `3.36 → 0.09 ms`; capture `audit-p12m_tears-20261208-053730-049a3b`)

## Stage 2 Multithreading & M6 Linux Release 4K Evidence (2026-12-11)

- **Environment & Binary Identity:** Linux `Release` (`build/linux-release/quakeray` SHA-256 `723E60D69AAB4ED7285383E52EE925F63FA2C30C8DA2C24108F3EE98A1C0AE53`, `id1/qray.pkz` SHA-256 `B183626506B6752A06F0174B683A9377B9C1029AEAB6184B31F905CA1A34F708`), `AMD Ryzen 9 7950X` (16C/32T), `AMD Radeon RX 9070 XT` (`radv Mesa 26.3.1`, Vulkan `1.4.363`), `3840x2160 @ 144 Hz` (`--fullscreen 2`), uncapped `vid_vsync 3`, `--stats-level 3`, `--warmup 4 --seconds 8`, `--no-sound`, `FocusVerified=true`, `FocusLosses=0`, `21/21` Release CTest passing. Note: frozen ragdoll/dismemberment chunks now use cached instanced BLAS (`RT_PhysicsChunkInstancedMeshKey`) instead of full world static BLAS rebuilds, eliminating combat settle freezes.

### M6-A: CPU Worker Scaling (`cpumax`, 1280x720, `vid_vsync 3`, `--warmup 3 --seconds 8`)

| Scenario | Workers | FPS | `cpu.frame` avg (ms) | `cpu.qrDrawFrame` avg (ms) | `wave_avg_ms` | `host.pass tot` (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `qr_ad_swamp` (Bogbottom) | 1 | 67.0 | 4.46 | 1.98 | 3.565 | 5.63 |
| `qr_ad_swamp` (Bogbottom) | 4 | 238.5 | 2.12 | 1.86 | 1.119 | 4.20 |
| `qr_ad_swamp` (Bogbottom) | 32 | 238.5 | 1.99 | 1.95 | 1.006 | 4.20 |
| `qr_fuma_start` (Fuma) | 1 | 274.8 | 2.12 | 1.39 | 1.550 | 3.65 |
| `qr_fuma_start` (Fuma) | 4 | 293.9 | 1.86 | 1.40 | 0.560 | 3.41 |
| `qr_fuma_start` (Fuma) | 32 | 204.7 | 1.68 | 1.51 | 0.615 | 3.24 |

- In entity-heavy `Bogbottom`, parallelizing Wave 2 + M3 (`CL_RelinkEntities`, flat particles, post-draw overlap) cuts `cpu.frame` from `4.46 ms` to `1.99 ms`, Wave 2 critical path (`wave_avg_ms`) from `3.565 ms` to `1.006 ms` (**3.54x**), and lifts `cpumax` throughput from `67.0` to **`238.5 FPS`** (**3.56x**).
- In light-entity `Fuma` at sub-4 ms `cpumax` frames, `-workers 4` peaks at **`293.9 FPS`** (`wave_avg_ms` `1.550 → 0.560 ms`); at `-workers 32` across 32 SMT threads, wakeup/shared-mutex contention lowers wall `cpumax` FPS to `204.7` even though `cpu.frame` improves from `2.12` to `1.68 ms`.

### M6-B: 4K FSR Resolution-Driven Scaling Sweep (`3840x2160`, `--rt-profile medium`, `vid_vsync 3`)

| FSR Preset (render share of 4K) | `Fuma` 2026-10-14 | `Fuma` M6 Now | `Fuma` `cpu.frame` / `gpu.frame` (ms) | `Bogbottom` 2026-10-14 | `Bogbottom` M6 Now | `Bogbottom` `cpu.frame` / `gpu.frame` (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Quality (`44.4%`) | 48.4 FPS (`20.66 ms`) | **59.60 FPS** (`16.78 ms`) | 12.25 / 16.39 | 45.6 FPS (`21.92 ms`) | **51.53 FPS** (`19.41 ms`) | 13.04 / 19.16 |
| Balanced (`34.6%`) | 60.8 FPS (`16.43 ms`) | **72.29 FPS** (`13.83 ms`) | 9.43 / 13.55 | 52.8 FPS (`18.94 ms`) | **63.27 FPS** (`15.80 ms`) | 9.60 / 15.54 |
| Performance (`25.0%`) | 74.2 FPS (`13.47 ms`) | **89.60 FPS** (`11.16 ms`) | 6.92 / 10.89 | 64.6 FPS (`15.49 ms`) | **79.26 FPS** (`12.62 ms`) | 6.46 / 12.33 |
| Ultra Perf. (`11.1%`) | 105.8 FPS (`9.45 ms`) | **140.99 FPS** (`7.09 ms`) | 3.06 / 6.93 | 73.2 FPS (`13.66 ms`) | **124.79 FPS** (`8.01 ms`) | 2.11 / 7.45 |

- Unweighted linear fit (`interval_ms ≈ a + b * p`, `p = (1/divisor)^2`):
  - **`Fuma`:** `interval ≈ 3.88 + 28.96 * p ms`, **`R² = 0.9999`** (max residual `0.07 ms`).
  - **`Bogbottom`:** `interval ≈ 4.16 + 34.04 * p ms`, **`R² = 0.9994`** (max residual `0.13 ms`).
- Every tested resolution step remains strictly GPU-limited (`cpu.frame_ms < gpu.frame_ms` down to `1280x720` internal render at Ultra Performance), eliminating the historical CPU ceiling (`Bogbottom` Ultra Perf. `73.2 → 124.79 FPS`).

### M6-C: 4K Scene Acceptance Matrix (`3840x2160`, `vid_vsync 3`)

| Scene | Profile | Preset | FPS | Mean (ms) | p95 (ms) | p99 (ms) | Max (ms) | `cpu.frame` (ms) | `cpu.draw` (ms) | `fence_wait` (ms) | `gpu.frame` (ms) | Target Status |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `qr_fuma_start` | `medium` | Quality | 59.60 | 16.78 | 17.39 | 17.75 | 18.12 | 12.25 | 3.47 | 10.59 | 16.39 | PASS (`>=45 FPS`, `p95<=22.22`) |
| `qr_fuma_start` | `medium` | Balanced | 72.29 | 13.83 | 14.48 | 14.83 | 15.15 | 9.43 | 3.48 | 7.81 | 13.55 | PASS (`>=60 FPS`, `0.0%` over `16.67`) |
| `qr_fuma_start` | `audit` | Quality | 61.47 | 16.27 | 16.93 | 17.11 | 17.32 | 11.97 | 3.40 | 10.50 | 16.08 | PASS (`>=45 FPS`, `p95<=22.22`) |
| `qr_fuma_start` | `audit` | Balanced | 73.51 | 13.60 | 14.14 | 14.26 | 14.40 | 9.33 | 3.44 | 7.82 | 13.28 | PASS (`>=60 FPS`, `0.0%` over `16.67`) |
| `qr_ad_swamp` | `medium` | Quality | 51.53 | 19.41 | 20.14 | 20.34 | 20.68 | 13.04 | 4.91 | 10.74 | 19.16 | PASS (`>=45 FPS`, `p95<=22.22`) |
| `qr_ad_swamp` | `medium` | Balanced | 63.27 | 15.80 | 16.46 | 16.76 | 17.67 | 9.60 | 4.88 | 7.32 | 15.54 | PASS (`>=60 FPS`, `1.6%` over `16.67`) |
| `qr_ad_swamp` | `audit` | Quality | 52.03 | 19.22 | 19.83 | 19.95 | 20.08 | 13.11 | 4.84 | 10.97 | 19.03 | PASS (`>=45 FPS`, `p95<=22.22`) |
| `qr_ad_swamp` | `audit` | Balanced | 64.02 | 15.62 | 16.27 | 16.41 | 16.86 | 9.60 | 4.86 | 7.50 | 15.42 | PASS (`>=60 FPS`, `0.2%` over `16.67`) |
| `qr_ad_start` (AD hub)* | `medium` | Quality | 49.09 | 20.37 | 21.14 | 21.39 | 21.93 | 17.39 | 2.48 | 15.61 | 20.01 | PASS (`>=45 FPS`, `p95<=22.22`) |
| `qr_ad_start` (AD hub)* | `medium` | Balanced | 60.41 | 16.55 | 17.29 | 17.56 | 18.08 | 13.70 | 2.42 | 12.11 | 16.36 | Mean `>=60 FPS` (`38.7%` over `16.67`) |
| `ad_tears` (`--map`) | `medium` | Quality | 45.31 | 22.07 | 23.45 | 23.77 | 24.31 | 18.03 | 2.93 | 16.35 | 21.87 | GPU-bound gap (`p95 23.45 > 22.22`) |
| `ad_tears` (`--map`) | `medium` | Balanced | 56.79 | 17.61 | 18.99 | 19.58 | 19.84 | 13.71 | 2.91 | 12.05 | 17.40 | GPU-bound gap (`56.79 < 60 FPS`) |

- \*`qr_ad_start` ran with `--allow-profile-overrides` because `ad/qray.lights.yaml` defines authored sky settings for map `start` (`rt_sky_clouds=0`, `rt_physical_sky=0`, `rt_physical_sun=0`).
- **Remaining M6 gap:** `ad_tears` (`--map ad_tears`) reaches `45.31 FPS` mean in Quality (`p95 = 23.45 ms`) and `56.79 FPS` in Balanced; `cpu.draw` is only `2.91–2.93 ms` while `gpu.frame` (`17.40–21.87 ms`) dominates `frame_fence_wait` (`12.05–16.35 ms`). Closing that tail requires GPU shader/ray-budget work rather than additional CPU worker threads.

## Stage 2 GPU Optimization & Clean `-nosteam` 4K Release Matrix (2026-12-22)

- **Environment:** `AMD Ryzen 9 7950X` (16C/32T), `AMD Radeon RX 9070 XT` (`radv Mesa 26.3.1`, Vulkan `1.4.363`), Linux `Release`, `3840x2160` (`--fullscreen 2`), `--rt-profile medium`, `vid_vsync 3`, `--seconds 8 --warmup 4 --stats-level 3 --no-sound`, isolated with `-nosteam` (no Steam config overlay, `ad/config.cfg` absent before every run, `steam_hits=0`). All 16 captures passed `FocusVerified=true`, `FocusLosses=0`, `Completed=true`, `ProfilerWindows.Complete=true`, and identical non-shader asset lists.
- **Binary & Pack Identities:**
  - **Stage-1 Baseline** (`vkquake-baseline-release-build`, Stage-1 + `ad_tears` startup freeze fix): `quakeray` SHA-256 `DDEDEC131B4713D1CA534E6ACB8338B406B1566C46CA7873BAAAE86D0203C29F`, `id1/qray.pkz` SHA-256 `1F4F1A67232A84BD7FC3F9192D3F2DEC6AACC4A232F5EF01991B2D2D5B8EF78B`.
  - **Final Stage-2 (Waves 2A–2C)** (`vkquake-stage2-release-build`): `quakeray` SHA-256 `1C42FE406EDBAC60FB500AD5595DF8F1F0F2EB002299036BF95F9B55B5E60DA5`, `id1/qray.pkz` SHA-256 `8DE1A39FDE41AE2CFE6F0C0CDE23D6947553CAD00E31E69BB169BB0320DB45AC`.
- **Note on comparability:** Prior 2026-12-11 M6 captures ran without `-nosteam`; the table below compares matched clean `-nosteam` Stage-1 Baseline vs Final Stage-2 runs on identical settings and scenes.

### Matched 4K Release Matrix (Stage-1 Baseline → Final Stage-2)

| Scene | Preset | Baseline FPS | Final FPS | Delta FPS | Mean (ms) | p95 (ms) | Over budget | `gpu.frame` (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `qr_fuma_start` (Fuma) | Balanced | 68.24 | **68.65** | +0.41 | 14.65 → **14.57** | 15.41 → **15.19** | 0.0% → 0.0% | 14.22 → **14.01** |
| `qr_fuma_start` (Fuma) | Quality | 56.89 | **57.85** | +0.96 | 17.58 → **17.29** | 18.30 → **18.02** | 0.0% → 0.0% | 17.14 → **16.84** |
| `qr_ad_swamp` (Bogbottom) | Balanced | 56.58 | **57.13** | +0.55 | 17.67 → **17.50** | 18.32 → **18.19** | 99.4% → 96.9% | 17.27 → **17.08** |
| `qr_ad_swamp` (Bogbottom) | Quality | 46.75 | **47.51** | +0.75 | 21.39 → **21.05** | 22.12 → **21.80** | 2.9% → **0.5%** | 20.98 → **20.64** |
| `qr_ad_start` (AD Hub)\* | Balanced | 54.12 | **55.45** | +1.33 | 18.48 → **18.03** | 19.18 → **18.63** | 99.6% → 99.6% | 17.88 → **17.38** |
| `qr_ad_start` (AD Hub)\* | Quality | 45.19 | **46.56** | +1.37 | 22.13 → **21.48** | 22.88 → **22.16** | 39.8% → **3.9%** | 21.57 → **21.00** |
| `ad_tears` (`--map`) | Balanced | 50.97 | **51.39** | +0.42 | 19.62 → **19.46** | 20.21 → **20.10** | 99.8% → 99.8% | 19.03 → **18.80** |
| `ad_tears` (`--map`) | Quality | 42.49 | **43.39** | +0.90 | 23.53 → **23.04** | 24.10 → **23.68** | 99.7% → 99.2% | 22.90 → **22.58** |

- \*`qr_ad_start` used `--allow-profile-overrides` for authored sky settings in `ad/qray.lights.yaml`.

### Key Per-Pass GPU Deltas (ms, Baseline → Final)

| Scene / Preset | `gpu.direct` | `gpu.reflgodr` | `id8.light_grid` | `id8.lv_trace+shade` | `id8.ssdo_trace+denoise` |
| --- | ---: | ---: | ---: | ---: | ---: |
| Fuma / Balanced | 1.602 → **1.568** | 0.379 → **0.194** | 0.001 → 0.001 | 0.350 → **0.340** | 0.393+0.641 → **0.381+0.624** |
| Fuma / Quality | 2.080 → **2.044** | 0.492 → **0.252** | 0.001 → 0.001 | 0.359 → **0.358** | 0.465+0.887 → **0.457+0.869** |
| Bogbottom / Balanced | 2.158 → **2.122** | 0.456 → **0.275** | 0.079 → **0.048** | 0.338 → 0.338 | 0.736+0.945 → **0.717+0.904** |
| Bogbottom / Quality | 2.896 → **2.822** | 0.593 → **0.359** | 0.079 → **0.047** | 0.366 → **0.341** | 0.885+1.369 → **0.863+1.269** |
| AD Hub / Balanced | 4.213 → **4.133** | 0.418 → **0.223** | 1.532 → **0.928** | 0.154 → 0.469 | 1.049+1.485 → **1.012+1.450** |
| AD Hub / Quality | 5.464 → **5.356** | 0.546 → **0.292** | 1.713 → **0.942** | 0.204 → 0.562 | 1.441+1.833 → **1.359+1.708** |
| `ad_tears` / Balanced | 3.783 → **3.741** | 0.427 → **0.244** | 0.359 → **0.154** | 0.933 → **0.351** | 1.012+1.420 → **0.990+1.385** |
| `ad_tears` / Quality | 4.867 → **4.854** | 0.548 → **0.311** | 0.357 → **0.157** | 1.052 → **0.359** | 1.416+1.689 → 1.433+1.667 |

- Note: `id8.light_grid` / `id8.lv_*` / `id8.ssdo_*` run on the async compute queue alongside graphics work, so `lv_trace+shade` can shift when async overlap changes even as total `gpu.frame` drops.
- **Async compute A/B (Wave 2B):** Disabling async compute (`rt_async_compute 0`) regressed `ad_tears` Quality (`43.16 → 42.45 FPS`, `+0.38 ms`) and `AD Hub` Quality (`46.11 → 44.60 FPS`, `+0.73 ms`). Kept `rt_async_compute 1` enabled.
- **Visual equivalence (`-nosteam`, `1280x720`, textured + gray unlit, static + post-motion):** **8/8 PASS**, 0 runtime/Vulkan errors. `ad_hub` (`load qr_ad_start`, post-motion pose `setpos 340 -195 344 -3 115 0`): `mae_rgb = 3.859–4.882`, `mean_luma_diff = 0.003–0.193`. `ad_tears` (`map ad_tears`): `mae_rgb = 4.085–5.206`, `mean_luma_diff = 0.009–0.141`.
- **Remaining gap:** `ad_tears` Quality (`43.39 FPS / 23.04 ms`, `p95 23.68`) and `Bogbottom`/`AD Hub`/`ad_tears` Balanced remain above `16.67 ms` (`60 FPS`) strictly on GPU frame cost (further gains require algorithmic/ray-budget trade-offs rather than lossless micro-optimizations).
