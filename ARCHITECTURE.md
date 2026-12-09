# Agent architecture index

Start here to locate code, not to learn the engine from scratch. Read [PERFORMANCE.md](PERFORMANCE.md) for measured costs, binary identities and capture locations before proposing an optimization.

**Verified source snapshot:** `1e155f61` plus the current dirty worktree, inspected 2026-10-26. This is not an assertion about master or another worktree. Function names are the durable lookup keys; recheck a changed function and its immediate caller/callee rather than treating a line anchor as durable.

Engine MCP use is mandatory for all agents under [AGENTS.md](AGENTS.md#mandatory-engine-mcp-workflow).
Start with `quakeray.server_status`, then use scoped `find_symbol` (`query`, `file`) and the available
reference/call tools. Confirm source identities and returned locations against this worktree; retain
diagnostics and partial coverage. File/IDE inspection supplements these tools only where coverage is
missing, with an explicit fallback reason. Do not assume another open project's index describes this branch.

## Task routing

| Question | Start at | Next boundary |
| --- | --- | --- |
| Where does a frame spend CPU time? | [CPU execution graph](#cpu-execution-graph), [performance contract](PERFORMANCE.md#measurement-contract) | Producer slots versus `qrDrawFrame` phases; do not mix nested timers. |
| Why are entities expensive? | [Geometry upload paths](#geometry-upload-paths) | Brush/alias preparation → `Scene::Upload` → staging/metadata → RHI AS recording. |
| What runs on the GPU? | [GPU execution graph](#gpu-execution-graph), [GPU pass index](#gpu-pass-index) | `NvrhiFrameSkeleton::Render`, then only the implicated pass/shader. |
| Is something culled? | [Visibility facts](#visibility-facts) | World marking, entity rejection and RT instance masks are different mechanisms. |
| Is the CPU waiting for the GPU/display? | [Synchronization and lifetime](#synchronization-and-lifetime) | Begin-frame fence, the acquire branch, RHI slot reuse, queue submission, present. |
| Where do assets, gameplay, UI or audio enter? | [Subsystem index](#subsystem-index) | Open the named entry point before expanding the search. |

## Coarse frame map

```text
Game: main → Host_Frame → _Host_Frame
 ├─ Input / commands / network polling
 ├─ Server simulation ticks: Host_ServerFrame → SV_Physics → QuakeC
 ├─ Client update: CL_ReadFromServer → CL_RelinkEntities / CL_UpdateTEnts
 ├─ Screen frame: SCR_UpdateScreen
 │   ├─ Begin renderer frame: frame fence / slot preparation / collector reset
 │   │   └─ Acquire task: present wait / swapchain image, overlapping CPU producers
 │   ├─ View setup and visibility / texture chaining
 │   ├─ CPU render-scene producers
 │   │   ├─ Static world submission / light recollection when dirty
 │   │   ├─ Sky, water and animated world surfaces
 │   │   ├─ Opaque entities, then alpha entities
 │   │   ├─ Smoke, classic particles and FTE particles
 │   │   ├─ Viewmodel + lights + teleports
 │   │   └─ Cluster prepare → top-up slices → finish + publication
 │   ├─ HUD / menu / telemetry geometry
 │   └─ qrDrawFrame → NVRHI RT/raster/compute recording → submit / present
 └─ Post-screen classic particle/smoke simulation and audio update
```

This is not a conventional raster `depth → opaque → transparent → viewmodel` pipeline. CPU producers upload geometry; shared RT passes consume world, entities and weapon geometry together. Some transparent geometry, smoke and particles use a raster overlay inside composition.

## Frame entry points

| Boundary | Real entry point → next call |
| --- | --- |
| Process loop | [`main`, `Quake/main_sdl.c:54`](Quake/main_sdl.c#L54) → [`Host_Frame`, `Quake/host.c:1056`](Quake/host.c#L1056) → [`_Host_Frame`, `:915`](Quake/host.c#L915). |
| Screen / view | [`SCR_UpdateScreen`](Quake/gl_screen.c#L1146) → [`V_RenderView`, `Quake/view.c:916`](Quake/view.c#L916) → [`R_RenderView`](Quake/gl_rmain.c#L1334). |
| Begin-frame API | [`GL_BeginRenderingTask`](Quake/gl_vidsdl.c#L3395) → [`qrStartFrame`](renderer/Source/qray.cpp#L502) → [`VulkanDevice::StartFrame`](renderer/Source/VulkanDevice.cpp#L1545) → [`BeginFrame`](renderer/Source/VulkanDevice.cpp#L256). This advances and prepares the frame slot but does not acquire an image. |
| Acquire-frame API | [`GL_AcquireRenderingTask`](Quake/gl_vidsdl.c#L3431) → [`qrAcquireFrame`](renderer/Source/qray.cpp#L509) → [`VulkanDevice::AcquireFrame`](renderer/Source/VulkanDevice.cpp#L314) → [`Swapchain::AcquireImage`](renderer/Source/Swapchain.cpp#L279). |
| End-frame API | [`SCR_DrawDone`](Quake/gl_screen.c#L1130) builds the heap snapshot after setup/viewmodel and every producer; [`GL_EndRendering`](Quake/gl_vidsdl.c#L4286) schedules [`GL_EndRenderingTask`](Quake/gl_vidsdl.c#L4247), which calls [`qrDrawFrame`](Quake/gl_vidsdl.c#L4259) → [`VulkanDevice::DrawFrame`](renderer/Source/VulkanDevice.cpp#L1566). |
| Backend orchestration | [`VulkanDevice::RenderThroughRhi`](renderer/Source/VulkanDevice.cpp#L1077) → [`NvrhiFrameSkeleton::Render`](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L834) → [`RhiFrameContext::EndSlot`](renderer/Source/RHI/RhiFrameContext.cpp#L130) → [`Swapchain::Present`](renderer/Source/Swapchain.cpp#L387). |

The C ABI is [renderer/Include/qray/qray.h](renderer/Include/qray/qray.h); its dispatch wrappers are [renderer/Source/qray.cpp](renderer/Source/qray.cpp). The renderer is [statically linked from `renderer/`](CMakeLists.txt#L238). `GL_*`/`gl_*` are inherited names, not evidence of an OpenGL backend. The [selected frame mode is `Traced`](renderer/Source/VulkanDevice_Init.cpp#L474).

## CPU execution graph

The scoped Terror Fuma producer investigation and its 4K FSR Balanced / volumetric sky Medium requirements are in [docs/fuma-cpu-optimization-plan.md](docs/fuma-cpu-optimization-plan.md). It covers entity slices, sky/water, alpha and upload contention; the particle and cluster workstream landed separately with PR #41 ([hand-off record](docs/branch-handoff-particle-cluster-cache.md)).

Order for an accepted, fully loaded game frame; conditional simulation ticks, map rebuilds and debug paths are abbreviated. **The render frame always runs as the task graph** (the `r_tasks` switch and its serial fork were retired on 2026-10-14): [the `SCR_UpdateScreen` task path](Quake/gl_screen.c#L1186) builds it, and the producer order follows [the `R_RenderView` task branch](Quake/gl_rmain.c#L1334). Workers must not touch shared non-atomic state: pose and scratch buffers are thread-local, geometry uploads take the device mutex, and profiler slots accumulate in thread-local buffers merged once per frame under a spinlock. The threading contract, the frame graph edges and the rules for adding producers are in [docs/multithreading.md](docs/multithreading.md).

```mermaid
flowchart TD
    host["_Host_Frame / Host_FilterTime"] --> previousEnd["GL_SynchronizeEndRenderingTask<br/>publish completed profiler window"]
    previousEnd --> input["Input, Cbuf_Execute, NET_Poll, CL_AccumulateCmd"]
    input --> simulation["CL_SendCmd / Host_ServerFrame / optional CSQC physics"]
    simulation --> client["CL_ReadFromServer / relink / temporary entities"]
    client --> screen["SCR_UpdateScreen / CPU frame timer begins"]
    screen --> beginFrame["GL_BeginRendering / qrStartFrame<br/>fence wait, slot preparation, dynamic collector reset"]
    beginFrame --> acquire["GL_AcquireRenderingTask / qrAcquireFrame<br/>present wait + swapchain image"]
    beginFrame --> view["SCR_SetupFrame / V_RenderView / R_SetupViewBeforeMark<br/>cpu.setup"]
    view --> visibility["R_MarkSurfaces<br/>cpu.mark; collect static efrags and chains"]
    visibility --> world["R_DrawWorldTask<br/>cpu.world; static upload / light recollection when dirty"]
    world --> sky["R_DrawSkyAndWaterTask<br/>cpu.sky; includes water and animated surfaces"]
    sky --> entities["R_DrawEntitiesTask, sequential chunks<br/>cpu.ents"]
    entities --> alpha["R_DrawAlphaEntitiesTask<br/>cpu.alpha"]
    alpha --> particles["R_DrawParticlesTask<br/>cpu.particles; smoke + classic + FTE"]
    particles --> weapon["R_DrawViewModelTask<br/>cpu.viewmodel; vm_draw + lights + teleports"]
    weapon --> cluster["cluster_prepare_task → cluster_topup_task (16 slices) → cluster_finish_task → cluster_publish_task (16 slices) → cluster_commit_task<br/>clust lists / clust topup / clust upload / clust publish"]
    cluster --> gui["SCR_DrawGUI / S_ExtraUpdate"]
    gui --> drawDone["SCR_DrawDone / draw_done<br/>capture immutable QrDrawFrameInfo snapshot"]
    drawDone --> sceneRecord["GL_EndRendering / qrDrawFrame<br/>snapshot-backed scene recording"]
    sceneRecord --> acquireJoin["FrameAcquireGate at present boundary"]
    acquire --> acquireJoin
    acquireJoin --> backend["final present recording / submissions / Present call"]
    backend --> screenEnd["RT_Prof_FrameEnd<br/>screen-end interval sample"]
    screenEnd --> tail["CL_RunParticles / R_SmokeUpdate / BGM_Update / S_Update / CL_DecayLights"]
    classDef wait fill:#fff0d6,stroke:#ab7100,color:#222
    class beginFrame,acquire wait
```

The acquire branch depends only on begin and can overlap this frame's CPU producers. The end task
starts after `draw_done` and records scene commands before joining the already-running acquire at its
present boundary. `previous-end → begin` and `previous-acquire → begin` remain. This overlaps
acquisition with the current frame's producer and scene-recording branches, not backend recording with
another frame's producers or backend; `FrameState` still exposes one active frame index.

[`_Host_Frame`](Quake/host.c#L915) can run networking/server simulation at a different rate from rendering. Classic particle and smoke simulation runs [after `SCR_UpdateScreen`](Quake/host.c#L1017); FTE's draw path also advances particle state using [particle dt](Quake/r_part_fte.c#L7057). Do not move all simulation into a fictitious pre-render `WorldUpdate()` node.

## GPU execution graph

Recording order of [the normal traced branch](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L708) of `NvrhiFrameSkeleton::Render`. Nodes show actual `gpu.*` capture buckets; feature gates can skip work. Arrows describe resource/recording order, not a synchronized CPU/GPU latency trace.

```mermaid
flowchart TD
    setup["setup<br/>copies, static/dynamic BLAS, TLAS, uniform, normal preprocessing"] --> clouds["clouds / sky<br/>procedural clouds and shadows or raster sky"]
    clouds --> primary["primary<br/>shared scene RT visibility / G-buffer"]
    primary --> decals["decals, if present"]
    decals --> godrays["godrays<br/>optional shadow-map raster + input trace/filter"]
    godrays --> refract["reflrefr<br/>glass, water, portals; particle proxy queries"]
    refract --> reflected["reflgodr, if pending"]
    reflected --> gradient["gradient<br/>denoiser reprojection, if enabled"]
    gradient --> direct["direct<br/>lighting / shadow rays"]
    direct --> indirect["indirect<br/>GI / bounce rays"]
    indirect --> compose["compose<br/>denoise, interleave, exposure, checkerboard<br/>raster overlay: world/alpha + smoke + particles<br/>HDR, glass blur, bloom, prepare-final"]
    compose --> upscale["upscale<br/>FSR; TAAU fallback"]
    upscale --> post["post<br/>pre-UI post-upscale effects"]
    post --> ui["ui<br/>HUD / menu / telemetry geometry"]
    ui --> postui["postui<br/>CRT / wipe, if active"]
    postui --> present["present<br/>fullscreen draw into acquired swapchain image"]
```

The god-rays shadow map is [inside `godrays`, after primary](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L1147), not a universal pre-opaque shadow stage. Ray-traced shadows also occur inside lighting passes. The [overlay callback occurs between checkerboard and HDR/final preparation](renderer/Source/RHI/RhiRtComposePass.cpp#L2071); its GPU time belongs to `compose`. There is **no dedicated world, entity or viewmodel GPU timer** in the [pass name list](renderer/Source/qray.cpp#L501); the particle branch appended a `particles` pass (`gpu.particles_ms`, pass 17 of 21; the three setup sub-passes `setup_blas`/`setup_tlas`/`setup_preproc` follow it) and a `rays.particle` counter, but world/entity/viewmodel GPU times remain inside their host passes.

UI-only frames use [the explicit `renderUiOnly` flag](Quake/gl_vidsdl.c#L4025) and [skip the 3D branch](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L792). Opening a menu over a loaded world does not by itself establish that the frame is UI-only.

## Subsystem index

Counter names below are CSV names from `rt_bench`; `rt_stats 3` displays the corresponding CPU profile, with different aggregation semantics described in [PERFORMANCE.md](PERFORMANCE.md#measurement-contract).

| Subsystem | Entry points / files to open | Responsibilities and hot paths | Profiler / evidence route |
| --- | --- | --- | --- |
| Input / frame pacing | [`Host_FilterTime`](Quake/host.c#L715), [`_Host_Frame`](Quake/host.c#L915), [`IN_Commands`](Quake/in_sdl.c#L486), [`IN_Move`](Quake/in_sdl.c#L687) | SDL input, command accumulation, FPS cap; [focus/pause/minimize sleeps](Quake/main_sdl.c#L110). | No dedicated input CSV slot; `host_speeds` is coarse. |
| Server / QuakeC | [`Host_ServerFrame`](Quake/host.c#L794) → [`SV_Physics`](Quake/sv_phys.c#L1199) → [`PR_ExecuteProgram`](Quake/pr_exec.c#L304); `sv_*`, `pr_*`, `net_*` | Simulation, collision, script execution and network state. | Outside `cpu.frame_ms`; inspect [host timing boundaries](Quake/host.c#L1038) if implicated. |
| Client / entity list | [`CL_ReadFromServer`](Quake/cl_main.c#L1058), [`CL_RelinkEntities`](Quake/cl_main.c#L733), `Quake/cl_parse.c`, `Quake/cl_tent.c` | Parse state, interpolate entities, emit trails/lights, fill `cl_visedicts`; static entities enter through [`R_StoreEfrags`](Quake/gl_refrag.c#L202). | Relinking usually precedes screen timing; `cpu.ents_ms` measures subsequent drawing/preparation, not this entire update. |
| View / visibility | [`R_SetupViewBeforeMark`](Quake/gl_rmain.c#L680), [`R_MarkSurfaces`](Quake/r_world.c#L793), [`R_CullModelForEntity`](Quake/gl_rmain.c#L165) | Camera matrices/frustum, BSP/PVS leaf selection, efrags, backface rejection and chains. | `cpu.setup_ms`, `cpu.mark_ms`; the serial path reports all marking there, while `r_parallelmark 1` adds `cpu.efrags_ms` (serial efrag pass) and `cpu.chain_ms` (per-texture chain slices). [Visibility facts](#visibility-facts). |
| Map / static world | [`R_NewMap`](Quake/gl_rmisc.c#L394) → [`GL_BuildBModelVertexBuffer`](Quake/r_brush.c#L699); [`R_DrawWorldTask`](Quake/gl_rmain.c#L1089) → [`R_DrawWorld`](Quake/r_world.c#L5186) | Build brush vertex storage, reset caches, flag static submission; submit geometry and collect emissive world lights when dirty. | `cpu.world_ms`; near-zero steady-state upload time does **not** mean no world GPU work. |
| Sky / water / animation | [`R_DrawSkyAndWaterTask`](Quake/gl_rmain.c#L1168), [`R_DrawWorld_Water`](Quake/r_world.c#L5204), [`R_DrawWorld_Animated`](Quake/r_world.c#L5214), `Quake/gl_sky.c`, `Quake/gl_fog.c` | Per-frame dynamic world surfaces and sky geometry; backend generates sky/cloud content. | `cpu.sky_ms` is broader than `gpu.sky_ms`; see GPU pass index. |
| Entity dispatch | [`R_DrawEntitiesOnList`](Quake/gl_rmain.c#L797) → pre-split opaque/alpha/sky lists (`rt_visible_split_t`) | Pre-pass splits visible opaque, alpha and sky-brush entities, filters statically covered entities, computes stable IDs, and skips empty brush passes cleanly. | `cpu.ents_ms`, `cpu.alpha_ms`, `cpu.ents_alias_ms`, `cpu.ents_brush_ms`, `cpu.ents_sprite_ms`. |
| Brush entities | [`R_DrawBrushModel`](Quake/r_brush.c#L301), [`R_DrawTextureChains`](Quake/r_world.c#L5169), [`RT_BatchSurface`](Quake/r_world.c#L4762), [`RT_FlushBatch`](Quake/r_world.c#L1343) | Thread-local surface grouping (skipping global texture chains when unordered), cached emissive local-proxy/rigid transform ([`shared/rt_phase12_helpers.h`](shared/rt_phase12_helpers.h)), cluster/style attribute caches, static brush promotion & incremental world emissive collection. | `brush_chain`, `brush_lights`, `brush_pack`, `brush_matrix`, `brush_styles`, `brush_cluster`, `brush_upload`; [current CPU priorities](PERFORMANCE.md#current-cpu-priorities). |
| Alias / enhanced models | [`R_DrawAliasModel`](Quake/r_alias.c#L949) → [`GL_DrawAliasFrame`](Quake/r_alias.c#L447) or [`R_DrawEnhancedModel`](Quake/r_alias.c#L627); [`GetPoseVertices`](Quake/r_alias.c#L122) | Pose/entity interpolation (zero-blend lerp skip), material surfaces, emissive model lights, RT/raster uploads, and settled static-alias promotion. Enhanced surfaces upload per-surface vertex/index slices (`firstvertex_vbo`/`firstindex`), each naming its own material and pass-through flags. | `cpu.alias_pose_ms`, `cpu.alias_lights_ms`, `cpu.alias_upload_ms`; upload includes backend CPU work. |
| Sprites | [`R_DrawSpriteModel`](Quake/r_sprite.c#L211) | Thread-local multi-bucket sprite quad batching (grouped by material/raster state key) and merged indexed submission ([`shared/rt_phase12_helpers.h`](shared/rt_phase12_helpers.h)). | `cpu.ents_sprite_ms`; `calls_raster`; GPU cost is not isolated. |
| Particles / smoke | [`R_DrawParticlesTask`](Quake/gl_rmain.c#L1243) → [`R_DrawSmoke`](Quake/r_smoke.c#L314), [`R_DrawParticles`](Quake/r_part.c#L1177), [`PScript_DrawParticles`](Quake/r_part_fte.c#L7013) → [`PScript_DrawParticleTypes`](Quake/r_part_fte.c#L6122) | Classic/FTE geometry, FTE state advancement, batching and raster submission; [collector proxy capture](renderer/Source/RasterizedDataCollector.cpp#L381) feeds reflected/refracted particles and is gated by `rt_particle_proxy_gate` (auto closes when the last completed frame neither traced a reflect/refract ray nor submitted a `PT_GLASS` instance; measured 2026-10-11, `perf/stage0/glass-gate-2026-10-11.md`). Classic simulation: [`CL_RunParticles`](Quake/r_part.c#L854); smoke: [`R_SmokeUpdate`](Quake/r_smoke.c#L251). The particle branch moves classic triangles to 24 B `QrParticlePoint` instances through [`qrUploadParticles`](renderer/Source/qray.cpp) and `RsParticlePoints.vert` (`r_particles_points`); FTE and smoke keep the vertex transport. | `cpu.particles_ms` plus the branch sub-slots `cpu.particles_sim/resolve/fill/upload` and `cpu.fte_convert`, the `gpu.particles_ms` pass, `rays_particle`, `rs_particles`, `calls_raster`; the gate decision runs in `setup`, the capture in `particles_upload`, the proxy build in `qrDrawFrame`. |
| Viewmodel | [`R_DrawViewModelTask`](Quake/gl_rmain.c#L1265) → [`R_DrawViewModel`](Quake/gl_rmain.c#L854) | Weapon/debug draw **and** entity lights, world-model lights, teleports. Weapon geometry uses the model upload paths and first-person visibility category. The cluster pipeline is its own task chain after this task. | `cpu.viewmodel_ms` inclusive; `cpu.vm_draw_ms` narrower, still includes debug drawing. Do not equate either with a GPU weapon pass. |
| Lights / DTAL / clusters | [`RT_UploadAllDlights`](Quake/gl_rmain.c#L419), [`RT_UploadAllElights`](Quake/gl_rlight.c#L771), [`RT_AddEmissiveLight`](Quake/r_world.c#L4022), [`RT_AddAliasEmissiveLights`](Quake/r_world.c#L3841), [`RT_UploadAllWorldModelLights`](Quake/r_world.c#L5317), [`RT_ClusterLightListsPrepare`](Quake/gl_rlight.c#L1276)/`Slice`/`Finish`/`PublishSlice`/`Commit` | Register lights, emissive pieces/groups, BSP-leaf cluster lists, reach/style filtering, fast/tail publication. The per-cluster top-up runs in 16 indexed slices (`cluster_topup_task`); the finish task merges, fills and prepares and the `cluster_publish_task` slices (16) resolve the list words with `cluster_commit_task` writing the tails and the bookkeeping. Continue at `rt_cluster_select.*`, `rt_dtal_groups.*`, `rt_dtal_lod.*`, `renderer/Source/{LightManager,ClusterLightLists}.cpp`. | `cpu.elights_ms`, `wmodel_lights`, `clusters`, `clust_*` (incl. `clust mark`/`clust grid`/`clust publish`); [cluster diagnostics](Quake/gl_vidsdl.c#L2503). GPU sampling: `Q2LightLists.hlsli`, `Q2ClusterLights.hlsli`. |
| Models / materials / files | [`Mod_LoadModel`](Quake/gl_model.c#L486), [`Mod_LoadBrushModel`](Quake/gl_model.c#L2626), [`TexMgr_LoadImage`](Quake/gl_texmgr.c#L2222), [`RT_MAT_Init`](Quake/rt_material.c#L1802), [`RT_LIGHT_Init`](Quake/rt_lights.c#L904), [`COM_InitFilesystem`](Quake/common.c#L2764), `Quake/rt_pkz.c` | BSP/MDL/MD3/MD5 loading, replacement textures, material/light YAML and PAK/PKZ search. Backend: [`TextureManager::CreateMaterial`](renderer/Source/TextureManager.cpp#L463), [`CheckForHotReload`](renderer/Source/TextureManager.cpp#L983). | `cpu.draw.hot_reload_ms`, `descriptors`; loading/rebuild costs are not steady-state entity timings. |
| Physics / ragdolls | **Host:** [`QR_Physics_OnClientRelink`](Quake/qr_physics_host.c#L2054), [`QR_Physics_UploadChunks`](Quake/qr_physics_host.c#L2374), [`QR_Physics_StaticChunksUpload`](Quake/qr_physics_host.c#L2358), [`QR_PhysicsHost_FillCoreConfig`](Quake/qr_monster_rules.c#L655), [`QR_Rig_ApplyQuakeRules`](Quake/qr_monster_rules.c#L668), `Quake/r_pinned_nails.{h,c}`, `Quake/r_pinned_nails_math.c`, `tools/qrig_baker.cpp`. **SDK (`qray::dismember`):** [`QR_Rig_BuildFromMD5`](renderer/Source/Physics/Rig.c#L1570), [`QR_RigBaker_Bake`](renderer/Source/Physics/RigBaker.cpp#L1581), `renderer/Include/qray/{rig,dismember_preset,mesh_cut,rig_baker}.h`, `renderer/Source/Physics/{Rig.c,DismemberPreset.cpp,MeshCut.cpp,RigBaker.cpp}`. **SDK (`qray::physics`):** [`QR_PhysicsCore_InitEx`](renderer/Source/Physics/PhysicsWorld.cpp#L562), `renderer/Include/qray/physics.h`, `renderer/Source/Physics/{PhysicsWorld,Ragdoll,Chunks}.cpp`. | Host owns Quake entity/monster rules (`QR_PhysicsHost_FillCoreConfig` scale & weapon/monster callbacks), BSP/alias/PAK ingestion (`qrig_baker`), pinned-nail projectile decals, and static chunk promotion (`QR_GEOMETRY_TYPE_STATIC` inside `R_DrawWorldTask`, consumed read-only by `r_alias.c`, `r_pinned_nails.c`, and `R_DrawViewModelTask`). SDK `qray::dismember` provides zero-dependency `.qrig`/MD5 skeletons, dependency-free `qray.dismember.yaml` parser/serializer, bounded-plane capped mesh cutting (shared with `quakerayeditor` under `renderer/editor/EditorDismember.*`, `renderer/editor/EditorPhysicsPanel.cpp`), and generic procedural SSDR rig baking; optional `qray::physics` runs the Jolt world, ragdolls, wall-pinning, and dismembered chunks parameterized via `QR_PhysicsCore_InitEx` (`meters_per_unit` + policy callbacks). | Host: `physics_world_tests`, `rig_loader_tests`, `ragdoll_runtime_tests`, `dismemberment_tests`, `pinned_nails_tests`. SDK: `qray_dismember_tests`, `qray_physics_world_tests`, `qray_ragdoll_runtime_tests`, `qray_editor_multiselect_tests`. |
| HUD / menus | [`SCR_DrawGUI`](Quake/gl_screen.c#L1020), `Quake/{gl_draw,menu,sbar}.c`, [`QR_GUI_BeginFrame`](Quake/qr_gui.cpp#L660) | CPU GUI geometry and ImGui callbacks → SWAPCHAIN raster list → [`RenderUi`](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L1923). | GPU `ui`; `cpu.draw.UI_record_ms` measures backend recording, **not** all CPU GUI construction. |
| Audio / music | [`S_Update`](Quake/snd_dma.c#L952), [`S_ExtraUpdate`](Quake/snd_dma.c#L1008), `Quake/{snd_openal,snd_acoustics,bgmusic,snd_codec}.c`, `qray::audio` (`renderer/Include/qray/audio_*.h`, `renderer/Source/Audio/`) | Spatialization, OpenAL Soft HRTF/EFX (`qray::audio`), BSP room/occlusion probing (`Quake/snd_acoustics.c`), and streaming/mixing; sound mutex can block. | `host_speeds` sound group; no dedicated audio CSV phase. |
| Tasks / profiling / tests | [`Tasks_Init`](Quake/tasks.c#L308), [`Task_Join`](Quake/tasks.c#L487); [`RT_Prof_Begin`](Quake/gl_vidsdl.c#L775), [`RT_Prof_FrameEnd`](Quake/gl_vidsdl.c#L853), [CPU profiler](renderer/Source/CpuFrameProfiler.h), [tests](CMakeLists.txt#L529) | The render frame always runs on the worker infrastructure (the `r_tasks` switch and its serial fork were retired on 2026-10-14); capture buffering and CPU/GPU instrumentation are distinct from execution. | [Performance contract and reproduction](PERFORMANCE.md#reproduction-and-update-protocol). |

## Geometry upload paths

Follow the producer and only the implicated backend boundary:

1. **Brush:** [`R_DrawBrushModel`](Quake/r_brush.c#L301) → [`R_DrawTextureChains`](Quake/r_world.c#L5169) / water path → [`RT_BatchSurface`](Quake/r_world.c#L4762) → [`RT_FlushBatch`](Quake/r_world.c#L1343) → `qrUploadGeometry` or `qrUploadRasterizedGeometry`.
   - Packing calls [`RT_GetBrushModelMatrix`](Quake/r_world.c#L857), [`RT_PackSurfaceLightStyles`](Quake/r_world.c#L1053), [`RT_ResolveBrushSurfCluster`](Quake/r_world.c#L4730). `brush_pack` contains these subslots; lights and flush/upload are separately bracketed.
2. **Alias:** [`R_DrawAliasModel`](Quake/r_alias.c#L1060) → [`GetPoseVertices`](Quake/r_alias.c#L150) / [`RT_AliasResolveRigidPose`](Quake/rt_alias_instancing.h#L29) / [`RT_AliasResolveInstancedMeshKey`](Quake/rt_alias_instancing.h#L69) → classic ([`GL_DrawAliasFrame`](Quake/r_alias.c#L566)) or enhanced ([`R_DrawEnhancedModel`](Quake/r_alias.c#L738)) uploads. [Only `cl.static_entities`](Quake/r_alias.c#L1256) join the world static submit; stationary rigid props and settled 1-pose 3D debris carry a non-zero `instancedMeshKey` into the resident TLAS-instanced BLAS cache (`rt_alias_instancing 1`).
3. **Shared RT upload:** [`qrUploadGeometry`](renderer/Source/qray.cpp#L276) → [`VulkanDevice::UploadGeometry`](renderer/Source/VulkanDevice.cpp#L2995). Eligible instanced alias draws hit [`Scene::TryUploadInstancedCached`](renderer/Source/Scene.cpp#L109) → [`ASManager::TryAddInstancedGeometry`](renderer/Source/ASManager.cpp#L930) → [`GeomInfoManager::WriteInstancedGeomInfo`](renderer/Source/GeomInfoManager.cpp#L609) at `INSTANCED_GEOM_OFFSET` without copying vertices; cache misses and standard dynamic draws fall through to [`Scene::Upload`](renderer/Source/Scene.cpp#L95) → [`AccumulateGeometryBounds`](renderer/Source/GeometryBounds.h#L52) → [`ASManager::AddDynamicGeometry`](renderer/Source/ASManager.cpp#L369) → [`VertexCollector::AddGeometry`](renderer/Source/VertexCollector.cpp#L285) / [`GeomInfoManager::WriteGeomInfo`](renderer/Source/GeomInfoManager.cpp#L339).
4. **Raster upload:** [`qrUploadRasterizedGeometry`](renderer/Source/qray.cpp#L174) → [`VulkanDevice::UploadRasterizedGeometry`](renderer/Source/VulkanDevice.cpp#L1718) → [`RasterizedDataCollector::AddGeometry`](renderer/Source/RasterizedDataCollector.cpp#L205) → DEFAULT / SKY / SWAPCHAIN lists and eligible particle proxies. Classic particle points use the parallel [`qrUploadParticles`](renderer/Source/qray.cpp) → `RasterizedDataCollector::AddParticles` transport (24 B instances, own per-frame stream and point pipeline).

These API calls perform CPU work **before** `qrDrawFrame`; their time is included in producer upload slots. Later `cpu.draw.staging_ms` is not the total cost of preparing or copying entity geometry.

The ImGui bridge advertises `ImGuiBackendFlags_RendererHasVtxOffset` during initialization and preserves command-local indices in [UploadDrawData](Quake/qr_gui.cpp#L276). `ImDrawCmd::VtxOffset` shifts only the uploaded vertex pointer; it must not be subtracted from the already-local indices. This supports draw lists above 65,535 vertices with 16-bit ImGui indices. [gui_draw_tests.cpp](tests/gui_draw_tests.cpp) exercises the real bridge using headless SDL and renderer stubs, including multiple rollover offsets, material/clip splits and exact vertex attributes; no GPU is needed.

### Dependency and data-flow graph

```mermaid
flowchart LR
    game["Quake C producers<br/>entity_t / qmodel_t / cb_context_t"] --> abi["qray C ABI<br/>QrGeometryUploadInfo / QrVertex / QrTransform"]
    abi --> device["VulkanDevice"]
    device --> scene["Scene / ASManager<br/>VertexCollector / GeomInfoManager"]
    device --> raster["RasterizedDataCollector<br/>draw lists / staging / particle proxies"]
    device --> lights["LightManager / ClusterLightLists / TextureManager"]
    scene --> as["RhiAccelStructs<br/>per-slot copies, BLAS/TLAS, history"]
    raster --> skeleton["NvrhiFrameSkeleton / RHI passes"]
    lights --> skeleton
    as --> skeleton
    skeleton --> frame["RhiFrameContext<br/>command list / retire queue / submission"]
    frame --> gpu["NVRHI Vulkan device / graphics queue"]
    device --> legacy["Legacy Vulkan command buffer<br/>also submitted by RenderThroughRhi"]
    legacy --> gpu
    gpu --> display["Swapchain present"]
```

This graph describes consumption, not C++ ownership. CPU geometry staging and NVRHI device-local copies are different buffers. The normal frame still [records/submits legacy Vulkan work after the RHI list](renderer/Source/VulkanDevice.cpp#L1133); do not assume that every `ASManager` call has been removed or that GPU timestamps cover both lists.

## GPU pass index

All files are under `renderer/Source/`; shader sources are [HLSL and shared `.hlsli` headers](renderer/Source/Shaders/), compiled by [build_shaders.ps1](build_shaders.ps1#L47). Generated layouts come from [GenerateShaderCommon.py](renderer/Source/Generated/GenerateShaderCommon.py); reflection checks are [CheckShaderProperties.py](renderer/Source/Shaders/CheckShaderProperties.py). Do not invent numeric bindings from an older layout.

| Bucket | Host entry point | Shader / data to follow |
| --- | --- | --- |
| `setup`, `setup_blas`, `setup_tlas`, `setup_preproc` | [`RhiAccelStructs::BuildStatic`](renderer/Source/RHI/RhiAccelStructs.cpp#L1216), [`BuildTopLevel`](renderer/Source/RHI/RhiAccelStructs.cpp#L2813), [`RecordVertexPreprocessing`](renderer/Source/RHI/RhiAccelStructs.cpp#L2421) | [`AppendDynamicSlot`](renderer/Source/RHI/RhiAccelStructs.cpp#L1777), `CmVertexPreprocess.comp.hlsl`; `BuildStatic` syncs world/movable BLASes and builds newly cached `PreferFastTrace` instanced BLASes; `BuildTopLevel` builds dynamic BLASes, emits filter-grid instances `[0..filterInstanceCount)` plus `DIRECT_GEOM` instanced draws into a power-of-2 TLAS, and runs dynamic normal preprocessing on filter instances. |
| `clouds`, `sky` | [`RhiCloudsPass::Render`](renderer/Source/RHI/RhiCloudsPass.cpp#L822), [`RhiProceduralSkyPass::Render`](renderer/Source/RHI/RhiProceduralSkyPass.cpp#L899), [`RhiRasterSkyPass::Render`](renderer/Source/RHI/RhiRasterSkyPass.cpp#L468) | `CmCloudNoise`, `CmSkyClouds`, `CmCloudShadow`, `CmAtmosphereLut`, `CmCosmicBackdrop`, `CmProceduralSky`, `RsSky`; one-shot 3D cloud LUTs + cosmic backdrop with partial-face cloud/cirrus updates and native 4K planets/rings/stars in primary rays. |
| `primary` | [`RhiRtPrimaryPass::Render`](renderer/Source/RHI/RhiRtPrimaryPass.cpp#L722) | `RtRaygenPrimary.rgen.hlsl` → `RaygenPrimary.hlsli`; TLAS, vertex data, G-buffer. |
| `decals` | [`RhiDecalPass::Render`](renderer/Source/RHI/RhiDecalPass.cpp#L235) | `RsDecal`; count-gated. |
| `godrays`, `reflgodr` | [`RhiShadowMapPass::Render`](renderer/Source/RHI/RhiShadowMapPass.cpp#L472), [`RhiRtGodRaysPass::RenderInput`](renderer/Source/RHI/RhiRtGodRaysPass.cpp#L903), [`RenderReflections`](renderer/Source/RHI/RhiRtGodRaysPass.cpp#L1010) | `ShadowMap`, `CmGodRays`, `CmGodRaysFilter`; scene AABB and shadow-map data. |
| `reflrefr` | [`RhiRtReflRefrPass::Render`](renderer/Source/RHI/RhiRtReflRefrPass.cpp#L785) | `RtQ2ReflectRefract.rgen.hlsl` → `RaygenPrimary.hlsli`; glass/water/portals, particle proxy queries. |
| `direct`, `indirect` | [`RhiRtDirectPass::Render`](renderer/Source/RHI/RhiRtDirectPass.cpp#L618), [`RhiRtIndirectPass::Render`](renderer/Source/RHI/RhiRtIndirectPass.cpp#L707) | `RtRaygenDirect`, `RtQ2Indirect`, `Q2LightLists.hlsli`, `Q2ClusterLights.hlsli`, `RaygenCommon.hlsli`; light sets, shadow/bounce rays. |
| `gradient`, `compose` | [`RhiRtComposePass::RenderGradientReproject`](renderer/Source/RHI/RhiRtComposePass.cpp#L2203), [`Render`](renderer/Source/RHI/RhiRtComposePass.cpp#L1877), [`RhiRasterOverlayPass::Render`](renderer/Source/RHI/RhiRasterOverlayPass.cpp#L1099) | `CmQ2*`, exposure/checkerboard, `RsWorld`, `RsSmoke`, `RsParticle`, `CmPrepareHdr/Final`; bloom is also inside composition. |
| `upscale` | [`RhiFsrPass::Render`](renderer/Source/RHI/RhiFsrPass.cpp#L117), [`RhiRtComposePass::RenderTaaU`](renderer/Source/RHI/RhiRtComposePass.cpp#L2241) | FSR Vulkan interop or `CmQ2TAAU`; [fallback selection](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L1586). |
| `post`, `postui` | [`RhiPostEffectPass::Render`](renderer/Source/RHI/RhiPostEffectPass.cpp#L516), [`RenderPostUi`](renderer/Source/RHI/RhiPostEffectPass.cpp#L831) | `Ef*`; post-UI effects include CRT/wipe rather than all post-processing. |
| `ui`, `present` | [`RhiUiPass::Render`](renderer/Source/RHI/RhiUiPass.cpp#L394), [fullscreen present recording](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L1711) | `RsSwapchain`, `RhiPresent`; `gpu.present_ms` is a GPU draw, not display/queue-present latency. |

## Visibility facts

| Path | Verified behavior | Source |
| --- | --- | --- |
| World PVS choice | `rt_enable_pvs` is locked to `0` read-only: it is a legacy client-side cull that was measured to drop some movables and some walls around corners from the traced image, so it no longer accepts console or configuration input; `0` selects `Mod_NoVisPVS`, not a blanket removal of all culling. | [Definition](Quake/gl_vidsdl.c#L117), [read-only lock](Quake/gl_vidsdl.c#L4502), [`R_MarkSurfacesPrepare`](Quake/r_world.c#L755). |
| SIMD world marking (removed) | The compiled-out `USE_SIMD`/`USE_SSE2` mark/cull/chain block and its `soa_leafbounds`/`soa_surfplanes` buffers were deleted in the stage-2.3 cleanup. World marking now has exactly two paths: the scalar `R_MarkVisSurfaces` (serial and `r_parallelmark 0`) and the chunked parallel marker `R_MarkLeafsChunked` (`r_parallelmark 1`); `r_simd` only gates the brush lightmap SIMD helpers. | [`R_MarkVisSurfaces`](Quake/r_world.c#L683), [`R_MarkLeafsChunked`](Quake/r_world.c#L545). |
| Scalar world / brush / alias | Scalar world leaf/backface tests and brush/alias model frustum rejection are conditional on `rt_enable_pvs`. | [`R_MarkVisSurfaces`](Quake/r_world.c#L683), [brush model guard](Quake/r_brush.c#L310), [enhanced model](Quake/r_alias.c#L627), [classic model](Quake/r_alias.c#L447). |
| Entity list versus RT visibility | Dynamic entities enter `cl_visedicts` during relinking; static efrags are collected during world marking. RT filter masks are then assigned independently of that list's name. | [Relink append](Quake/cl_main.c#L1017), [`R_StoreEfrags`](Quake/gl_refrag.c#L202), [`ASManager::GetTLASInstanceForFilter`](renderer/Source/ASManager.cpp#L481). |

**False shortcut:** "the renderer has no culling." **Unsafe inference:** "off-camera geometry cannot contribute." Primary visibility, reflection/refraction, GI, shadow rays and emissive lights have different consumers; changing submission needs contribution/quality tests, not just a camera-frustum test.

## Synchronization and lifetime

Potential blocking sites are code facts, not a claim that they caused the measured bottleneck.

Swapchain recreation episodes and maintenance-extension pair selection share the CPU-only policy in
[`SwapchainPolicy.h`](renderer/Source/SwapchainPolicy.h), exercised by `qray_swapchain_policy` in CTest.
Only a frame with successful acquisition and presentation rearms a forced SUBOPTIMAL rebuild.
Presentation fences are per image; teardown waits pending fences before retiring presentation resources.
Acquire polls those fences with `vkGetFenceStatus`, so completed presentation operations feed the
main FPS counter without blocking the renderer. FIFO pacing remains a separate `present_wait2` path.
QuakeRay maps `vid_vsync 1` to Adaptive (`VK_PRESENT_MODE_FIFO_RELAXED_KHR`), `2` to VSync
(`VK_PRESENT_MODE_FIFO_KHR`) and `3` to Off (`VK_PRESENT_MODE_IMMEDIATE_KHR`). No other host
values are accepted. SDK requests map directly to their selected Vulkan mode; an unsupported request
fails instead of selecting an unrelated mode.

| Boundary | Entry / lifetime rule | Timing interpretation |
| --- | --- | --- |
| Start / prepare | [`VulkanDevice::BeginFrame`](renderer/Source/VulkanDevice.cpp#L256) waits/resets engine fences, advances the frame slot, takes the previous slot's pending pre-frame command without submitting it, and prepares frame managers, collector and `Scene`. `qrStartFrame` does not acquire a swapchain image. | Happens before the setup/producer branch; acquisition is a separate task. |
| Acquire | [`GL_AcquireRenderingTask`](Quake/gl_vidsdl.c#L3431) → `qrAcquireFrame` → [`VulkanDevice::AcquireFrame`](renderer/Source/VulkanDevice.cpp#L314) → [`FrameAcquireGate`](renderer/Source/FrameAcquireGate.h) → [`Swapchain::AcquireImage`](renderer/Source/Swapchain.cpp#L279). It waits for the waitable-FIFO present dependency, submits any pending pre-frame command through its original `CommandBufferManager` slot, then sets the main frame wait semaphore. [`qrDrawFrame`](renderer/Source/VulkanDevice.cpp#L1620) retains lazy acquire for hosts that do not call `qrAcquireFrame`. | Depends only on begin and overlaps the current frame's CPU producers and scene recording. The end task joins it after recording and before the final present pass; `previous-acquire → next-begin` covers early exits. |
| RHI slot reuse | [`RhiFrameContext::BeginSlot`](renderer/Source/RHI/RhiFrameContext.cpp#L74) waits for the slot's completed graphics submission, drains retired resources, runs GC and opens its list. [`EndSlot`](renderer/Source/RHI/RhiFrameContext.cpp#L130) stores the new submission identity. | `cpu.draw.slot_wait_ms`, `slot_GC`, `RHI_submit`; do not substitute the engine fence for the RHI lifetime boundary. |
| Static & movable BLAS | [`R_NewMap`](Quake/gl_rmisc.c#L395), cvar invalidation → [`ASManager::SubmitStaticGeometry`](renderer/Source/ASManager.cpp#L403): device idle, static staging/build. [`RT_StaticAliasNeedsSubmit`](Quake/r_alias.c#L1218) covers only `cl.static_entities` and never demotes/promotes mid-level edicts; [`RT_DtalRequestRebuild`](Quake/r_world.c#L4123) sets `rt_require_world_light_recollect` instead of `rt_require_static_submit`. [`CF_STATIC_MOVABLE`](renderer/Source/RHI/RhiAccelStructs.cpp#L1096) uses double-buffered in-place `PerformUpdate` (`rt_movable_blas_refit 1`, decoupled from `rt_dyn_blas_update`). | World BLAS rebuilds happen only at map load/explicit invalidation (`world_rebuilds = 0` mid-level). Movable brush updates stay in-place without recreation when geometry shapes match. |
| Dynamic, instanced & TLAS | [`Scene::PrepareForFrame`](renderer/Source/Scene.cpp#L61) and [`ASManager::BeginDynamicGeometry`](renderer/Source/ASManager.cpp#L454) reset the slot's dynamic collector and instanced draw list while preserving history. Resident instanced alias BLASes (`ASManager::TryAddInstancedGeometry`, retired by `BuildStatic` via atomic `instancedGeneration`) live in the top end of static vertex/index storage; non-instanced dynamic BLASes keep monotonic peak upper-quartile headroom ([`MergeMonotonicPeakCounts`](renderer/Source/RHI/DynamicBlasShape.h#L149)), preallocated copy buffers, and power-of-2 TLAS sizing. | Avoids per-frame copies and BLAS/TLAS recreations during prop destruction and 3D debris bursts. Dynamic filter instances still build with [`PreferFastBuild`](renderer/Source/RHI/RhiAccelStructs.cpp#L83) (`rt_dyn_blas_update 0`), and [`WriteGeomInfo`](renderer/Source/GeomInfoManager.cpp#L339) / [`WriteInstancedGeomInfo`](renderer/Source/GeomInfoManager.cpp#L609) preserve motion history. |
| Brush caches | [`RT_GetBrushModelMatrix`](Quake/r_world.c#L857): last-entity thread-local exact-input reuse. [`RT_PackSurfaceLightStyles`](Quake/r_world.c#L1053): surface/entity/texture/transform/settings cache. [`RT_BrushClusterCacheReset`](Quake/r_world.c#L4715) is called when brush vertex storage is rebuilt. | Preserve keys, map/light invalidation and ownership; `rt_brush_persistent` [defaults to on](Quake/gl_vidsdl.c#L191) since the mover demo acceptance, and `0` keeps the per-frame dynamic path. |
| Submission / display | RHI list [signals the render-finished semaphore](renderer/Source/RHI/RhiFrameContext.cpp#L130); [the `RenderThroughRhi` submission tail](renderer/Source/VulkanDevice.cpp#L1077) also submits the legacy list, then calls [`Swapchain::Present`](renderer/Source/Swapchain.cpp#L387). | CPU submit/present buckets measure API call time, not GPU completion or scanout. |
| Diagnostics | [Screenshot handling waits for device idle](renderer/Source/RHI/NvrhiFrameSkeleton.cpp#L1817); [focus loss/pause/minimize sleeps](Quake/main_sdl.c#L110) and [audio locks](Quake/snd_dma.c#L827) are other blockers. | Keep screenshots outside capture; reject unfocused/paused runs. |

The task render graph relies on thread-local alias/brush scratch and caches, ordered static/dynamic
producers and synchronized geometry APIs. Keep those ownership boundaries when adding producers.
`SCR_DrawDone` builds an immutable heap-owned deep `QrDrawFrameInfo` snapshot after setup/viewmodel
and every producer has finished. This ordering is required for `vulkan_globals.view_matrix`, camera
derived values and viewmodel bob to describe the same rendered frame. The end task's draw inputs come
only from that snapshot and it frees it after recording. The host still joins the previous end and
acquire tasks before input. `previous-end → begin`, `previous-acquire → begin`, host input
synchronization, ordered backend recording and the one-active-index `FrameState` remain; acquisition
overlaps the current frame's producer and scene-recording branches only.

The reporting-window lifecycle is shared production code in [shared/rt_prof_window.h](shared/rt_prof_window.h),
called by `RT_Prof_FrameStart`, `RT_Prof_EndTaskRecord` and `RT_Prof_Update` in `Quake/gl_vidsdl.c`.
Per-invocation slot accumulation is thread-local (`RT_Prof_End`/`RT_Prof_Sample` take no lock on the
hot path); the accumulators are merged once per frame and the window publication/reset and
`RT_Bench_Report`'s snapshot run under the profiler spinlock. Enable/disable reset happens before
submission, and result writes plus pending release are one locked transaction. `prof_window_tests`
tests the same component with concurrent record/publication attempts.

## Developer tooling and machine ownership

Opt-in developer interfaces now include selected-translation-unit clangd symbols/references/
call edges and bounded paths, retained run comparisons/baseline promotion, isolated experiment
worktrees/builds/suites and research/image diagnostics. Index identities include source, headers,
compile database and backend version; diagnostics/unresolved coverage remain visible. CDB
warning-as-error flags are adjusted only in a temporary index database, never in the build.
The research store is a ledger linking these authoritative documents and captures, not a
second architecture specification. See the package README for activation and limits.

The [QuakeRay MCP package](tools/quakeray_mcp/README.md) exposes the existing indexes and
capture formats. Read-only tools do not launch the engine. Runtime jobs are operator opt-in,
use Windows Job Objects for owned-process containment, and retain incomplete captures as
unaccepted evidence. MCP does not change renderer execution boundaries or profiler counters.

[machine_guard.ps1](tests/perf/machine_guard.ps1) is shared by `build_win.ps1`, `run_stress.ps1`,
`run_menu.ps1` and `run_place.ps1`. It acquires `Local\QuakeRayPerformanceRun` and checks foreign
game/build owners before proceeding. Nested supervised calls reuse the acquiring PowerShell
thread rather than locking a parent and a different child against each other. This guard is
Windows-logon-session scoped, not a cross-session guarantee. Non-cooperating/manual launches
still require process checks and contaminated-run rejection.

Builds go strictly through [build_win.ps1](build_win.ps1): it prepares the MSVC environment
(`VsDevCmd`), applies the pinned NVRHI patch for the build and deploys the runtime assets. A bare
`cmake --build build\Debug` in a shell without that environment fails at compile time (`C1083` on
standard headers such as `assert.h`) and is not a supported build or verification entry point.

## Profiler lookup and maintenance

- Quake CPU slots & Phase 1 telemetry: [enum](Quake/glquake.h), [display/CSV names](Quake/gl_vidsdl.c), `rt_bench` (`host.detail`, `cpu.critpath`, `churn.*`), and the 6-tab `rt_stats` overlay ([`Quake/rt_stats_gui.c`](Quake/rt_stats_gui.c), page switch hotkeys).
- Backend CPU phases: [public enum](renderer/Include/qray/qray.h), [names](renderer/Source/qray.cpp), [`CpuPassForGpuPass`](renderer/Source/RHI/NvrhiFrameSkeleton.cpp).
- GPU buckets & subpasses: [names](renderer/Source/qray.cpp), `gpu.subpass` (`compose_temporal`..`post_copy`) / `gpu.idtech8`, [timer polling](renderer/Source/RHI/NvrhiFrameSkeleton.cpp). Renderer GPU totals cover the timed RHI list, not all host work or display latency.
- Fast-path helper tests: [`tests/rt_phase12_fastpath_tests.c`](tests/rt_phase12_fastpath_tests.c).
- Measured hotspots and evidence: [PERFORMANCE.md](PERFORMANCE.md). The staged cluster pipeline is edited by the particle workstream with the owner's approval (boundary note, 2026-10-10); navigation is not authorization to duplicate the remaining workstream paths.

When changing a listed boundary, update its links, ordering, counter scope and verified snapshot. Store new measurements in `PERFORMANCE.md` with save/settings/build/binary identity and raw capture location. Mark an unmeasured cost **unknown**; mark a hypothesis **unverified**. Do not turn an example, a function name or a historical report into a measured fact.

Index validation on 2026-10-08: 283 local links and 161 direct entry-point anchors checked across the new index, performance file, agent entry point and README; all three Mermaid graphs parsed and rendered. CLion MCP symbol/text lookup confirmed source coordinates, and its Markdown inspections reported no errors. This server did not expose `analyze_calls`; call ordering was checked in source instead.
