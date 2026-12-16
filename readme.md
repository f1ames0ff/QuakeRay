![QuakeRay logo](docs/media/quakeray-logo.png)

# QuakeRay

**QuakeRay** brings **full real-time path tracing** to the classic 1996 *Quake* on **Windows and Linux** — keeping every rocket jump, secret wall, mod, and feel of the original game intact while replacing baked 1990s lighting with physically simulated light, shadows, atmosphere, water, and reflections powered by Vulkan hardware ray tracing and [`QuakeRaySDK`](https://github.com/f1ames0ff/QuakeRaySDK).

[Download](https://github.com/f1ames0ff/QuakeRay/releases) · [What's new in v0.83.0](changelog.md) · [Report a problem](https://github.com/f1ames0ff/QuakeRay/issues)

---

## Features

QuakeRay is designed so you do not need to know anything about graphics programming to see the difference the moment you step through the Start map:

### 1. Real-Time Path Tracing & id Tech 8-Inspired Global Illumination
Instead of faking brightness with pre-baked lightmaps, QuakeRay traces real rays of light across the entire level every frame using an **id Tech 8-inspired lighting pipeline** enabled out of the box:
- **GPU World-Space Light Grid & 2-Pass Direct ReSTIR**: Cascaded light-grid culling (15-axis OBB bounds + power-weighted tail reservoir) paired with temporal and spatial **Direct ReSTIR** sampling replaces legacy per-cluster light lists by default, keeping complex multi-light rooms clean and responsive.
- **Cascaded & Local Irradiance Volumes + World Radiance Cache**: Cascaded world-space volumes, streaming active-room local volumes, and a temporal World Radiance Cache with same-frame warmup accelerate multi-bounce light transport, while **Dynamic Texture Area Lights (DTAL)** turn glowing panels and stained glass into soft area lights.
- **3-Tier Final Gather GI, Relief POM SSDO & Single-Pass Froxels**: Indirect global illumination (`Final Gather` with a Half/Quarter quality selector in the Lighting menu), height-mapped SSDO contact shadows, single-pass **Wronski transparency froxels**, and multi-window **Async Compute** overlap work together cleanly without sacrificing responsiveness.

### 2. Volumetric Light Shafts, Atmospheric Fog & 3D Volumetric Smoke
Sunlight, moonlight, spotlights, overhead skylights, and flickering torches cut through dusty catacombs and cavernous arenas as tangible beams of light. QuakeRay simulates shadowed **3D volumetric fog**, supports up to **64 simultaneous light-shaft sources** alongside cloud-shadowed **godrays**, and renders **3D froxel volumetric smoke** for explosions and weapon projectiles.

### 3. True Reflections, Smooth Static Water, Glass & Subsurface Scattering
Pools of water, slime, polished armor, metal floors, and true mirrors reflect the real 3D world around them — including flames, explosions, and monsters behind your back, not just what happens to fit on screen. Looking into deep water or through glass bends light realistically with distance absorption, **thin-sheet waterfalls**, **triplanar waves and foam**, lock-free smoothed water normals, and single-upload static world water, while **real-time Subsurface Scattering (SSS)** lets light soak softly into organic surfaces, wax, skin, and creatures.

### 4. Modern Reconstruction, Native HDR, AMD FSR 3.1 / FSR 4 & Frame Generation
QuakeRay pairs its id Tech 8 **Final Gather GI** and **hybrid Hi-Z SSR/RT specular** reconstruction (plus an optional **emissive A-SVGF denoiser**) with **native HDR output**, wide-gamut tone mapping, and brightness-scaled physical bloom to eliminate shimmering fireflies while preserving highlights cleanly.

To push resolution and framerates even further, QuakeRay builds **AMD FidelityFX Super Resolution 3.1 (FSR 3.1)** directly into the Vulkan pipeline on both Windows and Linux, supports runtime-loaded **AMD FSR 4 (`4.1.2`)** ML upscaling on Windows (signed AMD add-on DLLs) as well as native Linux (when a compatible `.so` provider is supplied, while preserving FSR 3.1 as a live fallback), and supports **FSR Frame Generation (`4.0.2` / `3.1.6`)** on Windows, letting you play crisp 1440p or 4K path tracing across a wide range of ray-tracing GPUs.

### 5. Analytic 4K Procedural Sky, 3D LUT Clouds & Cosmic Backdrops
Step outdoors and look up: QuakeRay renders a physically modeled **24-hour spherical atmosphere** (cached Rayleigh, Mie, and ozone LUTs) that transitions seamlessly from warm golden-peach sunrises and deep blue noon skies to directional sunsets and calm nights:
- **Native 4K analytic celestial bodies**: Sharp solar disc, phased **moon**, twilight-faded **starfield**, and **4K analytical planets with tilted rings** evaluated per ray.
- **3D LUT volumetric clouds & cirrus**: Prebaked 3D cloud noise with empty-space skipping and a high-altitude cirrus layer that shade themselves and dynamically eclipse the sun and its light shafts.
- **Cached procedural cosmic backdrops & presets**: Built-in **Milky Way**, **Nebula Rift**, **Alien Void**, and **Deep Galaxies** styles plus custom RGB atmosphere tints so surreal Quake dimensions keep their unmistakable otherworldly mood.

### 6. GPU-Physics Particles, Surface Stains, Stuck 3D Nails & Dynamic Decals
Classic Quake combat gains GPU-driven tactile feedback without breaking original gameplay:
- **GPU physics particles & liquid blood**: Surface-colored impacts, exact air-free BSP map liquid volumes, liquid blood dispersion, rain shatter, and selectable blood modes (`Classic` / `Liquid`).
- **Persistent world & moving-brush stains**: Blood, acid, and scorch stains accumulate cleanly in local object space across static map geometry as well as moving doors, lifts, and platforms.
- **3D nail ricochets, stuck nails & monster blood marks**: Fired nails spark off hard surfaces, physically embed into walls, moving brush entities, and monsters, and stamp dynamic-only red blood marks directly on monster meshes.
- **Dynamic decals**: Projected impact and molten scorch decals stay attached to both static geometry and moving brush entities (doors, lifts, and platforms).

### 7. Mods, Official Mission Packs & Quake Remastered Support
QuakeRay builds on QuakeSpasm and vkQuake compatibility while automatically discovering your installed Steam copy of *Quake* (**Original** or **2021 Remastered** — letting you pick if both are installed):
- Full support for official expansions: *Scourge of Armagon* (`hipnotic`), *Dissolution of Eternity* (`rogue`), *Dimension of the Past*, and *Dimension of the Machine*.
- Specially optimized for massive community overhauls like **Arcane Dimensions** (handling huge levels with 1,500+ active lights via the GPU Light Grid, Direct ReSTIR, Irradiance Volumes, and persistent geometry caching smoothly).
- Drop-in **Mods** menu supporting classic mod folders as well as Remastered add-ons.

### 8. Standalone Visual Editor (`quakerayeditor`)
Want to restyle an episode, paint glowing moss, tweak water roughness, or relight a favorite arena? You can do it live without ever opening Hammer/TrenchBroom or recompiling a `.bsp` map:
- Paint **PBR materials** (roughness, metalness, emission, glass, water, mirror, light projectors, Relief POM depth) and **feathered SSS masks** with a live circular brush directly on surfaces, or synthesize **4x upscaled PBR texture sets** locally on GPU via the integrated Vulkan AI pipeline (`quakeray_ai_worker`).
- Place, move, aim, and **marquee multi-select** custom point/spot lights with unified 3D translate/rotate gizmos, batch-edit groups of lights, author monster **Physics** dismemberment cut planes with live capped mesh slicing preview, and switch **cosmic sky / planet presets** alongside the **24-hour sky ephemeris**.
- Visual authoring lives exclusively in the **standalone `quakerayeditor`** app on Windows and Linux (no longer embedded inside the game binary); it exports `qray.materials.yaml`, `qray.lights.yaml`, and `qray.dismember.yaml` sidecar files loaded automatically by QuakeRay at runtime.

### 9. 3D Binaural HRTF Audio & Geometry-Aware Room Acoustics
Powered by **OpenAL Soft** through [`QuakeRaySDK`](https://github.com/f1ames0ff/QuakeRaySDK)'s reusable `qray::audio` module, QuakeRay pairs full 3D spatialization with live room acoustics derived from the level's actual geometry:
- **Neutral Bass-Flat HRTF & Direct First-Person Audio**: Uses a custom diffuse-field-equalized **Neutral HRTF** profile (`quakeray-neutral.mhr`) that keeps low-end punch intact while delivering crisp 360-degree binaural localization — with **Neutral**, **KEMAR**, or **Off** selectable in **Options → Sound Options**. First-person weapons, player voice, ambient beds, UI sounds, and music route through **direct uncolored stereo** channels, while OpenAL Soft's **23rd-order Sinc** resampler preserves native sample rates without aliasing.
- **Geometry-Aware OpenAL EFX Room Acoustics**: Real-time BSP ray probing around the listener adapts reverb to room scale, wall density, and open-sky exposure (**Off** / **Subtle** / **Normal** in Sound Options), letting tight stone corridors and huge arenas resonate naturally while open-sky courtyards vent sound upward instead of echoing indoors.
- **Wall & Underwater Occlusion + Exponential Distance Attenuation**: Solid-geometry wall occlusion and underwater submersion smoothly filter high frequencies without hollowing out bass, and smooth **exponential distance attenuation** with extended dynamic reach for explosions lets you hear distant thunderous blasts echoing across connected chambers.

### 10. Cinematography, Crisp Pixel-Art or Filtered Textures & Telemetry
- **Native HDR & film-grade color**: Wide-gamut tone mapping (**AgX**, **ACES**, **Reinhard**, and **Q2RTX** profiles), native HDR display output, brightness-scaled physical bloom, subtle near depth-of-field, 3D volumetric smoke, smooth weapon barrel heat glow with viewmodel-scale heat haze (and underwater smoke suppression), and automatic exposure.
- **Classic or ultra-sharp textures**: Pick classic crisp **Nearest** pixel art all the way up to **16x Anisotropic** texture filtering right in Video Options.
- **Built-in performance HUD & benchmarks**: Frame-time breakdown, GPU/CPU telemetry, and custom Quake cursor support.

### 11. Jolt Ragdoll Physics, Procedural Dismemberment & Wall-Pinning
- **Articulated Jolt Physics ragdolls**: Defeated enemies transition cleanly from animated rigs into jointed ragdolls colliding against world brushwork, movable brush entities, and other debris (`Options → Physics`), backed by [`QuakeRaySDK`](https://github.com/f1ames0ff/QuakeRaySDK)'s reusable `qray::dismember` and `qray::physics` libraries.
- **Full-weapon procedural dismemberment**: Lethal hits and shots on already-fallen corpses across shotgun, super shotgun, nailgun, super nailgun, grenade, rocket, and lightning weapons slice capped limb/torso segments driven by `qray.dismember.yaml`, `qray.physics.yaml`, 73 prebaked `.qrig` skeletons, and the offline `qrig_baker` tool.
- **Supernailgun wall-pinning & corpse nails**: Fatal Supernailgun hits within 45° of nearby walls pin the struck ragdoll limb permanently in place with a 1–3s bleeding stream, while nails stay embedded in corpses (with matching red blood entry marks) and eject when that limb is later severed.

> **Note:** QuakeRay is actively evolving. While core campaigns, mission packs, and major mods like Arcane Dimensions are well tested, some experimental custom mods or exotic map tricks may still show visual quirks.

---

## Requirements

- **OS:** **64-bit Windows (10/11)** or **64-bit Linux**. *(macOS is not supported because Apple platforms lack Vulkan hardware ray tracing extensions.)*
- **GPU:** Any graphics card with **Vulkan hardware ray tracing** (`VK_KHR_ray_query` and `VK_KHR_acceleration_structure`) and up-to-date drivers — NVIDIA GeForce RTX 2060+, AMD Radeon RX 6000 / 7000 / 9000+, or Intel Arc A/B-series.
- **Quake Game Files:** QuakeRay is an open-source engine and does not ship copyrighted level data. You need either a Steam/GOG install of **Quake** / **Quake Remastered** (`pak0.pak` and `pak1.pak`) or the free Shareware episode (`pak0.pak`).

---

## Installation & Quick Start

1. Download the latest archive for your platform from [Releases](https://github.com/f1ames0ff/QuakeRay/releases) (when available), or build from source below.
2. Extract the archive into its own folder. Keep the shipped shared libraries (`.dll` / `.so`), the `hrtf/` folder, and the `id1/` folder next to the `quakeray` executable.
   > **Updating an existing install:** Back up `id1/config.cfg` and any custom edits in `id1/qray.materials.yaml` before extracting a new version over an old folder.
3. Run **`quakeray.exe`** (Windows) or **`./quakeray`** (Linux).
4. **First launch tip:** Open **Options → Video Options** to pick your preferred **FSR 3.1** preset (Quality / Balanced / Performance) and texture filtering mode (`Nearest` through `16x Anisotropic`).

### Where to Put Quake Game Files
- **Steam (Automatic):** If *Quake* is installed via Steam and no local `pak0.pak` exists in `id1/`, QuakeRay locates your Steam library automatically. If both **Original** and **Remastered** are installed, QuakeRay lets you choose which edition to launch.
- **GOG / Epic / Retail Copy:** Copy `pak0.pak` and `pak1.pak` into the `id1/` folder next to `quakeray`, or launch with `-basedir /path/to/your/quake`.
- **Keep QuakeRay's asset files:** Always keep **`id1/qray.pkz`** and **`id1/qray.materials.yaml`** intact — they ship QuakeRay's PBR textures, sky/shader assets, and default material rules.

### Playing Mods & Mission Packs
- Place each mod folder (for example `ad` for *Arcane Dimensions*, `hipnotic` for *Scourge of Armagon*, or `rogue` for *Dissolution of Eternity*) next to `id1/`, then open the in-game **Mods** menu — or pass `-game ad` / `-hipnotic` / `-rogue` on the command line.
- Mods discovered inside a Steam installation also appear automatically in the **Mods** menu (local folders take priority). Mods and mission packs require the full registered `pak0.pak` + `pak1.pak` files.

---

## Roadmap

Planned milestones currently in active design and development:
- **NVIDIA DLSS & Expanded Upscaling**: Expanding NVIDIA DLSS and AI-accelerated frame reconstruction options alongside FSR 3.1 and Windows FSR 4 + Frame Generation.
- **Whole-Frame CPU Multithreading**: Expanding the engine's lock-light **task-graph render frame** further across gameplay and world extraction to keep high-refresh CPUs fed ([roadmap & milestones](docs/multithreading.md#roadmap-to-production-ready-whole-frame-multithreading)).
- **Expanded PBR & Mod Coverage**: Richer out-of-the-box material/SSS packs for official expansions and popular community mods.
- **Liquid & Material Refinements**: Further visual polish for stained/emissive water decals, sparse surface stain caching, and liquid lighting interactions.

*(Target benchmark bar: **45+ FPS at 4K FSR Quality** on reference hardware across maintained gameplay scenes. Roadmap items are engineering goals, not release-date promises.)*

---

## How to Send Bug Reports

If you hit a crash, visual artifact, or severe slowdown:

1. **Collect logs** by launching with `-condebug`:
   ```text
   quakeray -condebug
   ```
   Reproduce the issue, close the game, and grab **`qconsole.log`** (and **`crash.log`** on Windows if generated on an unhandled exception) from the working directory you launched from.
2. **Record a performance trace** (if reporting low FPS or stutters): open the console with **`~` / backtick** right before entering the slow area and run:
   ```text
   rt_stats 3
   rt_stats_dump_start
   ```
   Play for a few seconds and run `rt_stats_dump_end` (recording stops automatically after 30 seconds if you forget). Also run **`rt_stats_dump`** to append a single-frame cluster/light snapshot to **`qperfdump.log`**. Attach the generated **`stats-YYYYMMDD-HHMMSS.dump`** file from `id1/` (or your active mod folder).
3. **[Open an issue](https://github.com/f1ames0ff/QuakeRay/issues)** with your logs, map/mod name, GPU + driver version, display/FSR settings, and a screenshot if the problem is visual.

---

## Build from Source & Contributing

This section is for developers and contributors; players can skip it.

### Windows (PowerShell)
Install [Git](https://git-scm.com/download/win), Visual Studio Build Tools (**Desktop development with C++**), [CMake](https://cmake.org/download/) 3.23+ (required by the source-built FidelityFX SDK; renderer minimum is 3.20), [Ninja](https://ninja-build.org/), [Python 3](https://www.python.org/downloads/windows/), and a recent [Vulkan SDK](https://vulkan.lunarg.com/sdk/home) (with `dxc` and Vulkan C++ headers).

```powershell
git clone --recursive https://github.com/f1ames0ff/QuakeRay.git
cd QuakeRay
.\build_win.ps1 Debug
.\build\Debug\quakeray.exe
```

- Always use `.\build_win.ps1 Debug` (not raw `cmake --build`): it sets up the MSVC environment, builds shaders, deploys runtime assets, and applies the pinned NVRHI patch cleanly. Close any running QuakeRay instance first (`build_win.ps1` stops on `MACHINE_BUSY`).
- Optional standalone editor: `.\build_editor.ps1` → `.\build\editor\editor\quakerayeditor.exe`.

### Linux
With GCC/Clang, CMake 3.23+ (required by FidelityFX SDK; renderer minimum is 3.20), Ninja, Python 3, SDL2, OpenAL Soft, Vulkan SDK (`dxc`), and standard X11/Wayland development headers installed:

```bash
git clone --recursive https://github.com/f1ames0ff/QuakeRay.git
cd QuakeRay
./build_linux.sh
./build/linux-debug/quakeray
```

`./build_linux.sh` configures the engine, builds FidelityFX FSR 3.1 from source, compiles HLSL shaders to SPIR-V, packs `id1/qray.pkz`, and stages assets into `build/linux-debug/` (pass `QR_RUN_TESTS=1` to run the CPU test suite via CTest automatically). On Linux, the standalone `quakerayeditor` binary can be built standalone from the `renderer/` (`QuakeRaySDK`) CMake tree (`cmake -S renderer -B renderer/build`).

**Optional native Linux FSR 4 ML upscaling (transparency note):** QuakeRay bundles **no third-party FSR 4 binaries** on Linux — by default it uses the source-built open-source FSR 3.1 (`libamd_fidelityfx_vk.so`), while native Linux ML Frame Generation 4.x stays disabled. Because AMD distributes FSR 4.1.2 Vulkan shaders and ML weights only inside its Windows signed DLL (`amd_fidelityfx_upscaler_vk.dll` from `FidelityFX-SDK v2.4.0`), community native Linux providers such as [fsr4up-vk](https://github.com/auz466/fsr4up-vk) **use neither Wine/Proton nor any Windows code at runtime**: once at build time, the build script reads AMD's official DLL purely as a data archive (verified against AMD's SHA-256 checksum) to extract platform-independent Vulkan SPIR-V shaders and FP8/INT8 weights into a native Linux ELF `.so` (`amd_fidelityfx_upscaler_vk.so`). Build any `.so` locally from auditable source using your official `v2.4.0` DLL and place it into `ffx/` beside `quakeray` (or set `QRAY_FFX_DIR`).

### Developer Tools (`-developer` & `camera_observer`)
- Launch with `-developer` (sets `developer 1`) to enable verbose diagnostic logging and the standalone `camera_observer` console command for free-flying scene inspection (press `Space` in observer mode to pause or unpause world simulation while keeping HUD/visuals clean).

### Architecture & Agent Documentation
- [Architecture Index (`ARCHITECTURE.md`)](ARCHITECTURE.md) · [Performance Evidence (`PERFORMANCE.md`)](PERFORMANCE.md) · [Task-Graph Multithreading (`docs/multithreading.md`)](docs/multithreading.md)
- Contributors and automated agents working in this repository must follow [`AGENTS.md`](AGENTS.md#mandatory-engine-mcp-workflow), including using the **QuakeRay engine MCP** as the primary engine-inspection interface.

---

## Credits & License

Created and maintained by **f1ames0ff**, building on id Software's *Quake*, **QuakeSpasm**, and **vkQuake**, with the path-tracing renderer (`QuakeRaySDK`) derived from NVIDIA's **Quake 2 RTX** and extended with contributions from the community. See [AUTHORS.md](AUTHORS.md) and [changelog.md](changelog.md) for details.

QuakeRay and `QuakeRaySDK` are licensed under the **GNU General Public License, version 2 or later (GPLv2+)** — see [LICENSE.txt](LICENSE.txt). Original *Quake* game assets are copyright id Software / ZeniMax and are not included.

## Built With

These technologies help power QuakeRay. You do not need to install them separately to play.

<table>
  <tr>
    <td align="center"><a href="https://gpuopen.com/fidelityfx/"><img src="https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/main/docs/media/fidelityfxsdk-logo-rescaled.png" alt="AMD FidelityFX SDK logo" width="180"></a></td>
    <td align="center"><a href="https://www.vulkan.org/"><img src="https://www.khronos.org/assets/images/api_logos/vulkan.svg" alt="Vulkan logo" width="180"></a></td>
    <td align="center"><a href="https://github.com/NVIDIA-RTX/NVRHI"><img src="https://www.nvidia.com/content/dam/en-zz/Solutions/about-nvidia/logo-and-brand/01-nvidia-logo-horiz-500x200-2c50-d.png" alt="NVIDIA logo — NVRHI" width="180"></a></td>
  </tr>
  <tr>
    <td align="center"><a href="https://gpuopen.com/fidelityfx/">AMD FidelityFX SDK</a><br>FSR 3.1 / FSR 4 upscaling &amp; Frame Generation</td>
    <td align="center"><a href="https://www.vulkan.org/">Vulkan</a><br>Cross-platform graphics &amp; hardware ray tracing</td>
    <td align="center"><a href="https://github.com/NVIDIA-RTX/NVRHI">NVIDIA NVRHI</a><br>Renderer RHI command lists, bindings &amp; resources</td>
  </tr>
</table>

Also powered by [OpenAL Soft](https://openal-soft.org/) (3D HRTF spatial audio & EFX room acoustics) and [Dear ImGui](https://github.com/ocornut/imgui) (host dialogs and performance HUD).

Logos identify the technologies used, not sponsorship or endorsement. Vulkan and the Vulkan logo are registered trademarks of the Khronos Group Inc. AMD, NVIDIA and their logos belong to their respective owners.
