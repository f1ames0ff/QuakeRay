# Multithreading

How QuakeRay runs the CPU part of a frame on worker threads, and the rules for building on it.
Read [ARCHITECTURE.md](../ARCHITECTURE.md) first for subsystem routes; measured numbers live in
[PERFORMANCE.md](../PERFORMANCE.md).

All agents must follow the [mandatory engine-MCP workflow](../AGENTS.md#mandatory-engine-mcp-workflow).
Use the engine MCP to establish the current source, implicated callers/callees and retained evidence
before adapting a producer; document any unavailable tooling or incomplete coverage.

## Status and scope

- This is a reusable **CPU task-graph multithreading platform**: the existing worker pool and
  scalar/indexed task API are integrated with render producers, dependency ordering, data-ownership
  rules, synchronized upload channels and frame-aware profiling. Other CPU work can reuse it only
  after satisfying the same ownership and join contract.
- It is not a claim that the whole engine is parallelized or that arbitrary code is worker-safe.
  Input, command execution and server/client QuakeC simulation remain on the main-thread host path
  (while Jolt ragdoll/chunk jobs share `Quake/tasks.c` workers via `QR_Physics_Init`).
  Inside the backend `qrDrawFrame`, `QuakeRaySDK` (`RhiCommandRecorder`) records independent RHI
  passes in parallel across its worker pool by default (`QRAY_PARALLEL_CMD_RECORD=0` disables it
  for diagnostics), while host scene/producer uploads use explicit synchronization (`Reserve+Populate`
  short critical sections, `rasterUploadMutex`, and lock-free per-worker deferred light slots).
  `_Host_Frame` intentionally joins the previous frame's `GL_SynchronizeEndRenderingTask()` before
  polling input so pending backend work does not add ~2–3 ms of input-to-photon latency (especially
  when Frame Generation is active) and to keep command/map teardown barriers explicit.
- Swapchain acquisition is a separate task after begin and may overlap the current frame's CPU
  producers. The end task records the scene after `draw_done`, then joins acquire at the present
  boundary. `FrameState` still has one active frame index, so this is not full two-frame
  producer/backend overlap.
- The render frame always runs as a dependency graph of tasks. The `r_tasks` cvar and its serial
  fork were retired on 2026-10-14 (`changelog.md`); [SCR_UpdateScreen](../Quake/gl_screen.c#L1146)'s
  flag now only selects whether an out-of-band refresh joins the frame's end task before returning,
  while the host frame keeps deferring the end task into the next begin.
- With `r_parallelmark 1` the world texture chains are rebuilt in surface-index order instead of the
  scalar leaf first-touch order (owner-accepted 2026-10-11); at `0` the scalar `R_MarkVisSurfaces`
  runs as a single task. The code-level guarantee is predicate equivalence, not an identical chain:
  both paths chain exactly the surfaces that pass the same PVS/backface/sky tests, and the parallel
  path only reorders the chaining within one texture. The retained audit captures match in the modal/mean `calls_geometry` (not frame-exact), and the
  water-shot on/off provenance was not recorded (its fixtures were deleted), so those captures are
  not evidence of an identical chained set. Two shared dummy textures keep `rt_chain_index == 0` and
  are gathered into one surface bucket; this is benign because the slice chains each surface to its
  own `texinfo->texture`, which it re-reads. The order change is safe only while every head-of-chain
  flag (`SURF_DRAWTURB`, `SURF_DRAWTILED`, `SURF_DRAWSKY`, `SURF_NOTEXTURE`, `SURF_DRAWFENCE`) stays
  uniform across all surfaces of one texture; if a future change makes such a flag per-texinfo,
  the per-texture slicing must be revisited because batch grouping would stop being
  order-invariant.
- `cpu.wait_ms` is the main thread's join wait, not idle time.

## The task system

`../Quake/tasks.c` provides a configurable worker pool (`CLAMP (1, SDL_GetCPUCount (), MAX_TASK_WORKERS)` with `MAX_TASK_WORKERS` = 32, overridable via `-workers N` or `Tasks_InitWithWorkerCount`),
function tasks, indexed tasks (each index dynamically claimed atomically via `atomic_index` across workers for automatic work-stealing), and dependencies between
submitted tasks. When adding work:

- allocate with `Task_AllocateAndAssignFunc` or `Task_AllocateAndAssignIndexedFunc` (the payload is
  copied and limited to `MAX_PAYLOAD_SIZE` = 64 bytes; pointed-to buffers are not copied and must outlive their consumers), or `Task_TryAllocate` when a subsystem (such as `QR_Physics_Init`'s Jolt job-system bridge) prefers a non-blocking allocation with inline fallback on pool saturation;
- use `MAX_PENDING_TASKS` = 512 (`NUM_INDEX_BITS` = 9) and 55-bit masked epoch wrapping so `INVALID_TASK_HANDLE` (`0`) is never reused cleanly after wraparound;
- add every dependency **before** `after` is submitted — `Task_AddDependency` rejects self-dependencies, already-submitted `after`, and fan-out exceeding `MAX_DEPENDENT_TASKS` (64) via `Sys_Error`, and Debug builds run BFS cycle detection (`Task_DebugHasPath`);
- submit each task once (`user_submitted` guarded), avoid zero-work stalls (empty scalar `NONE` or `num_items == 0` indexed tasks complete their dependent chains cleanly), and join only from a non-worker thread (`Task_Join`, typically with
  `SDL_MUTEX_MAXWAIT`; `Tasks_IsWorker()` tells the caller whether it may be a worker and `Tasks_WorkerIndex()` returns `0..Tasks_NumWorkers()-1` on workers or `-1` otherwise);
- `Task_Join` triggers `Tasks_DumpStallDiagnostics` once per wait if the watchdog timeout elapses (`Tasks_SetWatchdogTimeoutMs`), dumping incomplete handles and optional `Task_SetDebugName` labels; call `Tasks_Shutdown` at exit (`Host_Shutdown`).

## The render frame graph

Entry: [SCR_UpdateScreen](../Quake/gl_screen.c#L1146) builds the task graph, builds the render graph
in [R_RenderView](../Quake/gl_rmain.c), and joins `draw_done` while pumping extra audio updates before calling `R_ReportFrameSpeeds`.

| Edge | Meaning |
| --- | --- |
| `prev_end_rendering_task -> begin_rendering_task`, `prev_acquire_rendering_task -> begin_rendering_task` | a new frame never reuses swapchain/gate state before the previous frame's end and acquire tasks finished |
| `begin_rendering_task -> setup_frame_task`, `setup_frame_task -> before_mark`, `begin_rendering_task -> before_mark` | frame start (`qrStartFrame`: frame fence, slot preparation, scene collector reset, light-registry frame preparation) happens before the setup pass, and the setup pass before everything that reads it; `qrStartFrame` does not acquire the swapchain image |
| `begin_rendering_task -> acquire_rendering_task` | acquisition starts only after the frame slot is prepared and advances in parallel with the setup/producer branch |
| `acquire_rendering_task -> qrDrawFrame present boundary -> end_rendering_task` | no task-graph edge blocks end at `draw_done`; the end task records scene commands, then `FrameAcquireGate` joins the already-running acquire and pending pre-frame submission before final present recording |
| `before_mark -> prepare_mark -> mark_leafs`, then `mark_leafs -> store_efrags` and `mark_leafs -> chain_slices -> chain_finish` (`r_parallelmark 1`; `cull_surfaces` aliases `mark_leafs`; with `r_parallelmark 0` one scalar `mark_surfaces` serves all three handles) | the efrag store and the visibility chain run after the view is set up; `R_MarkSurfaces` decides `rt_mark_parallel_frame` and `rt_chain_full_frame` and writes both **before** `Task_Submit(prepare_mark)`, `prepare_mark` clears the world texture chains and (on the parallel path) zeroes the shared `surfvis` bitmask, `mark_leafs` fills `surfvis` with atomic word runs, `chain_slices` rebuilds the world texture chains per texture in parallel (in steady frames only for the consumed set - the textures whose chains the sky, water and animated passes read; the full set when a static-submit or world-light-recollect window is open or `r_showtris` is on) and `chain_finish` publishes the chain totals |
| `chain_surfaces -> draw_world_task`, `store_efrags + draw_world_task -> partition_visedicts` | the visibility output feeds the world task (deferred light slot `0`); once static uploads and efrags finish, `R_PartitionVisEdictsTask` resets batch cursors, advances alias entity lerp state once per deduplicated entity (via generation-stamped `rt_ptr_dedup_t`) plus `&cl.viewent`, and builds `rt_opaque_edicts`, `rt_alpha_edicts`, and `rt_sky_brush_edicts` |
| `partition_visedicts + draw_world_task -> draw_sky_task`, `-> draw_water_anim_task`, `-> draw_entities_task`, `-> draw_alpha_entities_task`, `-> draw_view_model_task`, `before_mark + draw_world_task -> draw_particles_task` | Wave 2 producers run concurrently after `draw_world_task` closes the static-geometry window and `partition_visedicts` finalizes read-only entity lists; `draw_entities_task` (`RT_ENTITY_BATCH_SIZE` = 16) and `draw_alpha_entities_task` (`RT_ALPHA_BATCH_SIZE` = 8) steal micro-batches atomically across `num_workers` workers using per-worker `worker_cb_contexts[worker_idx]` and per-worker deferred light slots `1u + worker_idx` (`QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS` = 64); sky (`CBX_SKY_AND_WATER`) and water+animated (`CBX_WATER_ANIM`) run in separate tasks; viewmodel runs in Wave 2 |
| `draw_sky_task, draw_water_anim_task, draw_entities_task, draw_alpha_entities_task, draw_particles_task, draw_view_model_task -> scene_flush_task` | post-Wave-2 single-threaded flush: `qrFlushDeferredLightUploads`, `RT_UploadAllElights`, `R_ShowTris`, `R_ShowBoundingBoxes`, world-model lights, teleports, distortion, FX, pinned nails, physics chunks, and `RT_LightGridReachFlush` |
| `scene_flush_task -> draw_done_task`, `draw_gui_task -> draw_done_task` (`rt_gui_draw_done_task = scene_flush_task`) | all CPU scene producers, `R_SceneFlushTask` (including deferred light flushes and GPU Light Grid reach metadata), and GUI draws complete before `SCR_DrawDone` captures the immutable end-task snapshot |
| `draw_done_task -> end_rendering_task`, `acquire_rendering_task -> qrDrawFrame present boundary -> end_rendering_task` | the end task waits for the producer/GUI branch, records RHI/Vulkan scene passes (`RhiCommandRecorder` records independent passes in parallel by default), then joins acquisition before final present recording |

## Host frame overlap, client relink & unified Jolt pool (Stage 2 M3)

- **Two-phase `CL_RelinkEntities`** ([cl_main.c](../Quake/cl_main.c)): when `cl.num_entities >= 64` and `Tasks_NumWorkers () > 1`, entity interpolation (`CL_LerpEntity`, missing-packet removal marking, and independent `EF_ROTATE`) runs in 32-entity indexed worker slices (`CL_RelinkEntitiesSlice`), followed by a single-threaded ascending `CL_RelinkCommit` that preserves `InvalidateTraceLineCache`, `CL_AttachEntity`, tracking helpers, dlight `rand()` order, trails, `PScript_*`, and `cl_visedicts` ordering.
- **Flat compact classic particles** ([r_part.c](../Quake/r_part.c)): classic particles use a contiguous `particles[0..num_active_particles)` pool (`RT_ParticleAllocSlot` + single-pass linear compaction in `CL_RunParticles`), avoiding linked-list pointer chasing.
- **Post-draw task overlap** ([host.c](../Quake/host.c)): after `SCR_UpdateScreen` joins `draw_done_task`, `_Host_Frame` runs `Host_PostParticlesTask` (`CL_RunParticles`) and `Host_PostWeaponAndSmokeTask` (`RT_WeaponFX_Update` -> `R_SmokeUpdate`) concurrently while main-thread audio (`BGM_Update`, `S_Update`, `CL_DecayLights`, `CDAudio_Update`) executes and `GL_EndRenderingTask` runs backend recording. `Host_SynchronizePostDrawTasks ()` joins them before `time3` and on every abort/reset/map-change/shutdown barrier (`_Host_Frame` `setjmp`, `Host_ClearMemory`, `Host_Shutdown`, `R_NewMap`, `Mod_ClearAll`).
- **Pre-input `GL_SynchronizeEndRenderingTask` barrier (conservative low-latency boundary)** ([host.c](../Quake/host.c)): `_Host_Frame` joins `prev_end_rendering_task` and `prev_acquire_rendering_task` before `Host_PollInputAndCommands ()` rather than deferring until `SCR_UpdateScreen`. This preserves minimum input-to-photon latency (avoiding ~2–3 ms added input age, which becomes more noticeable with Frame Generation enabled) and guarantees clean command/map/resource ownership.
- **Unified Jolt physics job system** ([qr_physics_host.c](../Quake/qr_physics_host.c)): `QR_Physics_Init` wires `Quake/tasks.c` into `qr_physics_config_t` (`submit_job` using non-blocking `Task_TryAllocate`, `get_max_concurrency` clamped to `1..4`) so Jolt ragdoll/chunk jobs share the host worker pool instead of spawning a duplicate OS thread pool (`Tasks_Shutdown` runs after `QR_Physics_Shutdown`).
- **Read-only parallel entity contract** ([shared/rt_render_ownership.h](../shared/rt_render_ownership.h)): Wave 2 entity drawers use `const entity_t *` evaluation (`R_EvaluateAliasFrame` / `R_EvaluateEntityTransform` / `RT_ResolveEffectiveEntityAngles`) while all lerp state advances once before Wave 2 in `R_PartitionVisEdictsTask` (`R_AdvanceAliasEntityLerp`). Teardown barriers (`R_NewMap`, `Mod_ClearAll`, `Host_ClearMemory`) join both `Host_SynchronizePostDrawTasks` and `GL_SynchronizeEndRenderingTask` and assert `!Tasks_IsWorker ()`.

`GL_AcquireRenderingTask` calls `qrAcquireFrame`; `VulkanDevice::AcquireFrame` waits for the
waitable-FIFO present dependency, submits the pending pre-frame command through the
`CommandBufferManager` slot that owned it, and then installs the main frame wait semaphore.
`FrameAcquireGate` is an exactly-once, failure-propagating barrier between that worker call and the
end task. `qrDrawFrame` still acquires lazily when a host does not call `qrAcquireFrame`. Acquisition
overlaps the current frame's CPU producers and scene command recording; only final present recording
waits for the image, and this is not another frame's backend overlap.

`draw_entities_task` (`RT_ENTITY_BATCH_SIZE` = 16) and `draw_alpha_entities_task` (`RT_ALPHA_BATCH_SIZE` = 8) are indexed over `num_workers` (`CLAMP (Tasks_NumWorkers (), 1, MAX_TASK_WORKERS)`) and dynamically steal micro-batches via `rt_opaque_batch_cursor` / `rt_alpha_batch_cursor`, drawing through per-worker `vulkan_globals.worker_cb_contexts[worker_idx]` and deferred light slots `1u + worker_idx`. `R_DrawViewModelTask` draws first-person weapon geometry using worker light slot `1u + worker_idx`; `R_SceneFlushTask` then runs single-threaded after all Wave 2 producers finish to flush deferred lights (`qrFlushDeferredLightUploads`), upload elights/world-model lights/teleports/FX/physics chunks, and upload GPU OBB Light Grid reach metadata (`RT_LightGridReachFlush`), replacing the retired 5-stage CPU cluster pipeline.

**Static-geometry window.** `R_DrawWorldTask` calls `qrBeginStaticGeometries` … `qrSubmitStaticGeometries`
(`gl_rmain.c#L1138`/`#L1150`). Inside that window only `QR_GEOMETRY_TYPE_STATIC` and
`STATIC_MOVABLE` uploads are accepted; `Scene::Upload` throws `QR_WRONG_FUNCTION_CALL` for dynamic
geometry. Order every dynamic uploader after `draw_world_task`, and keep static uploads inside the
world task.

**The end-task boundary.** `GL_EndRenderingTask` is the one producer that outlives its frame: the
main thread joins `draw_done` inside `SCR_UpdateScreen`, then continues into the host tail while the
end task still runs. `SCR_DrawDone` copies `QrDrawFrameInfo`, every pointed-to parameter/post-effect
value and the nested referenced values into an immutable heap-owned snapshot after `setup_frame`,
viewmodel and every producer has completed. It must not move earlier: `V_CalcRefdef` and
`R_SetupMatrices` run on that branch, and capturing before them pairs a stale camera matrix with the
current viewmodel transform. The end task's draw inputs come only from that snapshot, never host
stack values, cvars or `cl.*` globals, and it frees the snapshot after `qrDrawFrame` and profiler
recording. That removes the end task's host-global read dependency, and
`_Host_Frame` intentionally keeps `GL_SynchronizeEndRenderingTask()` before `Host_PollInputAndCommands ()`
both to satisfy ordered `previous-end -> begin` / `previous-acquire -> begin` resource lifetimes
and to avoid adding ~2–3 ms of input-to-photon latency (critical with Frame Generation enabled):
the synchronizer joins the end first, then the acquire; normally the end's present-boundary gate has already joined it, and the second join covers
early renderer exits. Debug builds check the boundary: the end task raises `rt_end_task_running` and
the input phase asserts it is clear, and `rt_end_task_delay_ms` stretches the task to exercise the
check.
The task's profiler results carry a frame serial and are merged into the sample of their own frame
(`RT_Prof_EndTaskRecord`). The shared production component [rt_prof_window.h](../shared/rt_prof_window.h)
owns the reporting-window lifecycle. `RT_Prof_FrameStart` joins any previous end task before applying
enable/disable changes, so the first captured frame cannot be reset after submission. An end-result
callback writes the slot sums, renderer samples and benchmark data under the profiler lock; only
then does the component release its pending count, in the same critical section. Publication and
accumulator clearing also share one critical section. A window must have closed frames, no open
frame and no outstanding end result to publish. Both the host-start join and the screen-end update
can publish; the latter remains deferred while the current end task is running.

[prof_window_tests.cpp](../tests/prof_window_tests.cpp) exercises this same component with real
threads and a paused result writer, both completion orders, multi-frame windows, and disable/re-enable
transitions. It checks payloads, denominators and exactly-once publication, not just a counter predicate.

## Worker rules

The contract for work added to the graph:

- Put producer buffers in task-owned or thread-local storage; do not add new shared mutable state
  without a lock or an ordering edge. The shared channels the graph relies on are listed below.
- Tasks inside the frame's draw graph are joined before the main thread executes the next command
  buffer, so their reads of cvars and `cl.*` are ordered by that join. The end task is the
  exception, kept in order by its own boundary (see above); do not extend a task past the join.
- Call renderer `qr*` entry points only through the synchronized ones listed below, and follow the
  static-geometry window rule for uploads.
- Touch profiler/bench state only through the `RT_Prof_*` helpers: per-invocation slots accumulate
  into a thread-local buffer, and the per-frame merge and the window publication/reset run under
  the profiler lock. Light flushing, GPU Light Grid reach uploads (`RT_LightGridReachFlush`), DTAL
  collection/upload, and world-model light uploads run on the single-threaded `R_SceneFlushTask`
  after Wave 2 joins; the light report reads them only after `draw_done_task` completes.
- `Mem_*` uses mimalloc, but allocator thread safety does not make its owner/container safe.
  Audit allocation, publication, reallocation and freeing together; do not assume hunk/zone helpers
  are interchangeable worker allocators. The console's buffer lock likewise does not authorize
  arbitrary worker-side command, cvar, UI or logging mutations. Avoid per-object allocation/printing.

The graph currently relies on:

- `VulkanDevice::geometryUploadMutex` in [VulkanDevice.h](../renderer/Source/VulkanDevice.h) —
  short reservation/publication lock for `UploadGeometry`, `UpdateGeometryTransform`,
  `UpdateGeometryTexCoords`, `SubmitStaticGeometries`, `StartNewStaticScene`, while dynamic vertex,
  index, transform, and `ShGeometryInstance` population (`Reserve+Populate` + allocation-free
  `FlatUidTable`) runs outside the lock into disjoint staging slices;
- `VulkanDevice::rasterUploadMutex` — held only during slice reservation/enqueue for
  `UploadRasterizedGeometry`, `UploadParticles`, `SetParticleProxyGate`, `UploadDecal`,
  `UploadPortal` after input validation and spatial conversion run lock-free;
- `LightManager::registryMutex` and `DeferredLightUploadQueue` (`QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS` = 64
  isolated per-worker slots flushed synchronously in `R_SceneFlushTask`, see
  [LightManager.h](../renderer/Source/LightManager.h)); the renderer's API counters are `std::atomic`;
- parallel RHI pass recording (`RhiCommandRecorder`, enabled by default; `QRAY_PARALLEL_CMD_RECORD=0`
  forces single-threaded recording) and `CommandBufferManager::StartMaintenanceCmd` /
  `SubmitMaintenance` isolating background upload synchronization from active graphics command pools;
- the profiler spinlock in [gl_vidsdl.c](../Quake/gl_vidsdl.c#L533) — the once-per-frame TLS merge,
  the window publication/reset and `RT_Bench_Report`'s snapshot; per-invocation accumulation runs
  into a thread-local buffer without the lock (a thread claims its pool slot once);
- the parallel-mark state in [r_world.c](../Quake/r_world.c#L418): `rt_mark_parallel_frame` is
  decided and written by the submitting thread before `Task_Submit(prepare_mark)`, which is what
  lets `R_MarkSurfacesPrepare` read it without a lock; `rt_mark_parallel_built` is fixed at map
  load. The same pre-submit path writes `rt_chain_full_frame` (full chains when
  `rt_require_static_submit` or `rt_require_world_light_recollect` is set, or `r_showtris` is on),
  and the `rt_chain_textures`/`rt_chain_consumed` arrays built in `RT_MarkParallel_NewMap` hold the
  steady-state consumed-texture subset the chain slices walk. `surfvis` (allocated with the world
  model in [r_brush.c](../Quake/r_brush.c#L772), freed in
  `Mod_FreeModelMemory`) is written by atomic word runs in the chunked marker and read by the chain
  slices after the `mark_leafs` edge; the `rt_mark_tex_start`/`rt_mark_tex_surfaces`/
  `rt_mark_tex_polys` arrays are built once in `RT_MarkParallel_NewMap`, each chain slice writes its
  own `rt_mark_tex_polys[index]` and `chain_finish` merges them;
- thread-local scratch: the alias pose buffer (`tempstorage` in
  [r_alias.c](../Quake/r_alias.c#L135)) and the fan/scratch buffers in
  [gl_heap.c](../Quake/gl_heap.c#L42);
- thread-local caches with a reset generation: the surface-pack entity cache
  ([r_world.c](../Quake/r_world.c#L980)) and the brush-cluster cache
  ([r_world.c](../Quake/r_world.c#L4702)). `RT_SurfacePacksReset` / `RT_BrushClusterCacheReset` bump
  the generation at map load and each thread clears its own table on first use. The buried-answer
  DTAL cache follows the same ownership rule through `RT_BuriedCacheReset`, and so does the
  point-cluster resolve cache ([gl_rlight.c](../Quake/gl_rlight.c#L1114)): one slot table per thread
  with the map identity kept in the table, and per-thread hit/miss/nanosecond counters that
  `RT_PointClusterCacheStats` sums. Its readers all run on the main thread after the frame's join
  (`RT_Prof_FrameStart`, `RT_Prof_FrameEnd`, `RT_Prof_Update`), which is what keeps the unlocked sum
  correct;
- the profiler/upload-trace thread-local slots: one `rt_prof_tls_pool` accumulator per thread
  ([gl_vidsdl.c](../Quake/gl_vidsdl.c#L510)) and the upload-lane attribution stack
  (`g_uploadLane`/`g_uploadLaneStack` in [VulkanDevice.cpp](../renderer/Source/VulkanDevice.cpp#L1479));
  the wait/hold counters they feed are atomic device counters, read once per frame in
  `RT_Prof_FrameEnd`;
- the emissive skip-table and watch-table spinlock (`RT_EmisSkipLock`) — covers skip
  lookup/insertion and reset, the watch-table lookup and filter reset, and the non-atomic
  per-watch style fields (`min_style_scale`, `styles`); the per-watch counters are atomic, and
  the report snapshots the skip table under the lock before printing;
- the styled-light index (`RT_BuildStyledLightIndex`) — built on the single-threaded map-load path
  right after `RT_ParseElights`, only read by draw tasks afterwards;
- the colour cache (`rt_colors`) — refreshed by `RT_ColorsRefresh` on the main thread in
  `R_RenderView`, workers only read it.

When you add a producer that runs on a worker, ensure its shared writer/reader pairs are ordered by
a dependency edge or protected by a lock. Preserve scene content, stable IDs, transforms, material
flags and renderer semantics in both task and serial modes; parallel submission order need not be
byte-identical, and FPS alone does not establish visual equivalence.

## Agent checklist: adapting an existing solution

Apply this to optimizations and bug fixes as well as new tasks. A solution that works only in the
serial branch is not ready for integration.

1. **Locate and measure.** Use MCP to identify the producer, its caller/callee and consumers.
   Select the matching baseline from PERFORMANCE.md and verify binary/assets/settings identity.
   Do not move work to threads merely because it looks expensive; measure the critical path.
2. **Write the ownership map.** For every input, output and cache, identify its writer, readers,
   execution phase and lifetime. Include function/file statics, lazy parsing, cache misses,
   diagnostic tables, counters, map/material invalidation and teardown, not just the main loop.
   Each shared writer/reader pair needs an ordering edge, a single owner or complete lock coverage.
3. **Choose the execution model.** Keep pure preparation independent from renderer upload/commit
   where possible. Use task-owned/per-index outputs or thread-local scratch. Distinct indexed
   slices must not mutate the same model/cache entry without protection. Thread-local caches need
   reset generations; shared caches need protected lookup, computation/publication and invalidation.
   Do not create a separate worker pool or parallel backend recording path without a design review.
4. **Wire the task graph.** Put the shared kernel in the appropriate existing producer, or add a
   producer to `R_RenderView`. Register dependencies before submission. Require
   setup/visibility/entity-list readiness for the data read; require `draw_world_task` completion
   before dynamic uploads. Join CPU-producer outputs before `draw_done_task`; keep acquisition on its
   own `begin -> acquire -> end` branch and keep backend recording behind both branches. Some
   visibility handles alias each other outside parallel-mark mode; do not assume they always name
   distinct tasks or add self-edges.
5. **Respect frame lifetime.** A copied task payload or outer `QrDrawFrameInfo` does not extend
   pointed-to stack or temporary data. Work that outlives the producer graph must own every nested
   value and have an explicit synchronization contract; `SCR_DrawDone`'s capture and the end task's
   heap-snapshot ownership are the example. Keep the end-task join before input, menus and commands. Map changes, resource
   rebuilding and freeing must wait for the tasks that still reference the old generation. Do not
   join from a worker or call main-thread device-idle helpers there.
6. **Preserve instrumentation.** Use `RT_Prof_*` and the shared window component, not direct writes
   or a new ad hoc pending counter. Result data and completion acknowledgement are one locked
   transaction; enable/reset precedes submission. Compare interval/FPS between modes, not summed
   worker slot times. Update ARCHITECTURE.md/PERFORMANCE.md when boundaries or counters change.
7. **Verify the final revision.** Build through `build_win.ps1 Debug -Tests`, run the relevant tests,
   and compare matched captures against the task-frame baseline (the serial fork was retired on
   2026-10-14; its bisection baseline no longer exists). Check visual/scene correctness as
   well as timing. Exercise applicable collisions, capacity limits, invalidation, map transitions,
   cold enable/disable and early/late completion. Test the production kernel/state machine with
   real payloads and controlled interleavings, not only predicates or manually simulated counters.
8. **Hand off evidence.** Record source/binary identity, MCP inspections and gaps, the ownership map,
   new DAG edges, tests and capture identities. Separate observed gains from hypotheses and state
   untested cases. The task frame is the engine's only render path since 2026-10-14.

## Measurement

- The task frame is the only render path; no override selects it.
- Use `-StatsLevel 3 -EnableStatsAfterWarmup` to enable profiling in an already loaded game.
  Combine it with `-Overrides @('rt_end_task_delay_ms 30')` for delayed-end activation.
  Window dumps expose `cpu.window_id`, `cpu.window_frames` and `cpu.renderer_samples`; the runner
  requires multiple advancing windows, nonzero draw-frame averages and matching frame/result counts.
- Task mode changes the meaning of the CPU counters: `cpu.wait_ms` is the join wait, and per-slot
  sums accumulate worker wall times across parallel tasks — they can exceed the frame interval and
  are **not** comparable to serial slot values. Use the frame interval/FPS for on/off acceptance.
- Paired Debug captures (same binary, 8 s warmup + 6 s capture): FSR Balanced — Fuma
  28.49 → 20.00 ms, Bogbottom save 39.48 → 29.76 ms, AD hub 22.41 → 21.01 ms; FSR Quality — Fuma
  27.84 → 23.97 ms, Bogbottom fresh spawn 44.06 → 35.93 ms, AD hub 24.28 → 24.03 ms. The frame is
  still CPU-bound at 4K: the GPU time scales with the FSR mode (Bogbottom fresh spawn
  26.9 → 15.0 ms from Quality to Ultra) while the graph's wall time stays at ~31–34 ms. The
  Debug-era reading is kept for provenance; on the 2026-10-14 Release binary the acceptance
  profile is GPU-bound instead (the interval tracks the GPU snapshot down to a 1280x720 render).
  See PERFORMANCE.md for the full matrix, this scaling fit and the identities.

## Roadmap status (`M1–M6` + `M2.4`)

A mature multithreaded engine does not run every function on a worker: input, UI/window ownership,
ordered QuakeC execution and final present submission retain a single owner. The table below tracks
actual status on the `v0.84.0` codebase:

| Milestone | Status | Summary of implementation & remaining scope |
| --- | --- | --- |
| M1. Complete render-path ownership | **Closed** | Wave 2 drawers use read-only `const entity_t *` evaluation after `R_PartitionVisEdictsTask`, post-join speed/debug reporting, teardown barriers (`Host_SynchronizePostDrawTasks` + `GL_SynchronizeEndRenderingTask`), `render_ownership_tests` + `prof_window_tests` passing under TSan. |
| M2. Remove measured serialization bottlenecks (`M2.A` + `M2.B` + `M2.4`) | **Closed** | `QuakeRaySDK`: `Reserve+Populate` staging slices, `FlatUidTable`, split `rasterUploadMutex`, 64-slot `DeferredLightUploadQueue`, and parallel RHI pass recording (`RhiCommandRecorder`, default-on). Host: dynamic work-stealing `draw_entities_task` / `draw_alpha_entities_task`, split sky vs water/anim, parallel viewmodel + `R_SceneFlushTask`. |
| M3. Extend beyond render producers | **Closed** | Two-phase parallel `CL_RelinkEntities`, flat classic particles + parallel post-draw particles/smoke/weapon FX, unified Jolt job-system bridge (`QR_Physics_Init` -> `Task_TryAllocate` on `Quake/tasks.c`), and documented pre-input `GL_SynchronizeEndRenderingTask` barrier preserving minimal input latency. |
| M4. Harden the task runtime | **Closed** | Empty indexed range completion, 64-bit masked epochs, `512` slots / `64` dependents, Release guards, Debug BFS cycle check, `Task_TryAllocate`, watchdog stall diagnostics, clean `Tasks_Shutdown`, covered by `task_runtime_tests`. |
| M5. Establish production validation and default-on readiness | **Closed** | Render task graph default-on since `2026-10-14`; validated via TSan, ASan/UBSan, 20-case SDK GPU chaos suite + 185.5s parallel soak (`0` Vulkan validation errors), 1–32 worker matrix, 20-cycle `id1`/`ad` transition storms, visual equivalence (`tex` + gray), and Linux/Windows CI. *(Standalone photo-mode/editor flows remain outside the automated chaos harness.)* |
| M6. Meet the performance program | **CPU Closed; GPU Tail Open** | CPU ceiling eliminated across 4K FSR sweeps (`R² = 0.9994–0.9999`, GPU-bound down to Ultra Perf; `cpumax` Bogbottom `67 -> 238.5 FPS`). Remaining GPU pass optimizations needed to meet 4K `p95 <= 22.22 ms` (Quality) and `>= 60 FPS` (Balanced) on `ad_tears` / `AD Hub` without reducing visual quality. |

### Stage 2 Validation & M5/M6 Summary

- **Targeted ThreadSanitizer (`-fsanitize=thread`):** Clean `0`-race, `0`-deadlock runs across `task_runtime_tests` (3x), `prof_window_tests` (3x), `render_ownership_tests`, `rt_alias_instancing_tests`, SDK `qray_multithreading_upload_tests`, `qray_parallel_hardening_cpu_tests`, and SDK `qray_physics_world_tests` (with external job-system bridge).
- **Automated live & SDK suites ([`tests/perf/multithreading_stress.py`](../tests/perf/multithreading_stress.py)):**
  - Worker-count matrix (`-workers 1, 2, 4, 8, 16, 32`) with live `rt_stats 0 -> 3 -> 0` and `rt_end_task_delay_ms 30 -> 0`: `6/6 PASS`.
  - Transition storms (`id1` 20x @ `32w`, `ad` 20x @ `32w`, `id1` 4x @ `2w + 15ms` delay), SDK `20/20` GPU chaos suite + 185.5s parallel soak, and `6/6` RHI parallel vs single parity (`MAE = 0.0000`): all **PASS** with `0` Vulkan validation errors.
  - Visual & scene-submission equivalence (`-workers 1` vs `-workers 4/32`, `ad` `qr_fuma_start`, `1280x720`): both standard textured (`rt_no_textures 0`) and isolated gray lighting (`rt_no_textures 1`) matched across static and motion frames (`155.9 -> 170.2–170.8 FPS` median in controlled `1280x720` FSR Quality runs after `M2.4`). Menu UI-only capture (`tests/perf/run_menu.py --smoke`) also passed (`ProcessExitCode = 0`).
- **Backend recording (`M2.4`) & M6 status:** Parallel NVRHI pass recording (`RhiCommandRecorder`, enabled by default; `QRAY_PARALLEL_CMD_RECORD=0` disables) shipped alongside `v0.78.0` / `QuakeRaySDK 0.84.0`. On `Fuma` and `Bogbottom`, 4K Quality and Balanced targets pass cleanly; `ad_tears` and `AD Hub` tails remain GPU-bound (`PERFORMANCE.md`) and are addressed by GPU pass optimizations rather than additional CPU worker threads.

## Known limitations

- The serial fork is retired (2026-10-14): the engine always runs the multithreaded frame, and
  `r_parallelmark 0` is the remaining serial-vs-chunked marker choice for world marking.
- `r_gpulightmapupdate` now only selects the non-interpolated lightstyle path in `R_AnimateLight`;
  the GPU lightmap update task and the `lightmaps[].modified` field were removed in the Tier A port
  (see H14 in `docs/upstream-porting-synthesis.md`).
- Watchdog diagnostics report hung dependencies in `Task_Join` (configurable via `Tasks_SetWatchdogTimeoutMs`,
  default 5000 ms), though tasks themselves still run cooperatively without preemption.
