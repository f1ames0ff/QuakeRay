cmake_minimum_required(VERSION 3.20)

option(QR_BUILD_TESTS "Build headless renderer GPU regression tests" OFF)
if(QR_BUILD_TESTS)
    enable_testing()
endif()
project(quakeray LANGUAGES C CXX)

include(CTest)

# ============================================================================
# C / C++ Standard
# ============================================================================
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ============================================================================
# Options (matching VS project defines)
# ============================================================================
option(USE_CODEC_MP3    "Enable MP3 audio codec (libmad)"     ON)
option(USE_CODEC_VORBIS "Enable Vorbis audio codec"           ON)
option(USE_CODEC_WAVE   "Enable WAVE audio codec"             ON)
option(USE_CODEC_FLAC   "Enable FLAC audio codec"             ON)
option(USE_CODEC_OPUS   "Enable Opus audio codec"             ON)
option(USE_CODEC_XMP    "Enable XMP tracker music"            ON)
option(USE_CODEC_UMX    "Enable UMX (Unreal) music"           ON)
option(USE_CODEC_MIKMOD "Enable MikMod tracker music"         OFF)
option(USE_CODEC_MODPLUG "Enable ModPlug tracker music"       OFF)

option(ENABLE_MIMALLOC  "Use mimalloc allocator"              OFF)
option(QR_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer (GCC/Clang)" OFF)

# ============================================================================
# Platform detection
# ============================================================================
if(WIN32)
    set(QUAKERAY_PLATFORM_WINDOWS ON)
elseif(APPLE)
    set(QUAKERAY_PLATFORM_MACOS ON)
else()
    set(QUAKERAY_PLATFORM_LINUX ON)
endif()

# ============================================================================
# Compiler settings
# ============================================================================
if(QUAKERAY_PLATFORM_LINUX)
    add_compile_definitions(_GNU_SOURCE)
endif()

include(CheckCCompilerFlag)

if(MSVC)
    # Match VS project: /W4, WX, no exceptions, multiprocessor.
    # The strict flags are scoped to C only: the vendored qray renderer
    # (C++) sets its own /W3 /EHsc flags in renderer/CMakeLists.txt.
    add_compile_options("$<$<COMPILE_LANGUAGE:C>:/W4>" "$<$<COMPILE_LANGUAGE:C>:/WX>" "$<$<COMPILE_LANGUAGE:C>:/MP>")
    add_compile_options("$<$<COMPILE_LANGUAGE:C>:/wd4100>" "$<$<COMPILE_LANGUAGE:C>:/wd4127>" "$<$<COMPILE_LANGUAGE:C>:/wd4389>" "$<$<COMPILE_LANGUAGE:C>:/wd4702>" "$<$<COMPILE_LANGUAGE:C>:/wd4706>" "$<$<COMPILE_LANGUAGE:C>:/wd5286>")

    # VS project default defines
    add_compile_definitions(
        _CRT_NONSTDC_NO_DEPRECATE
        _CRT_SECURE_NO_WARNINGS
        _WINSOCK_DEPRECATED_NO_WARNINGS
    )

    # Disable exception handling (C project)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:/EHsc->)

else()
    # GCC/Clang flags matching Makefile
    add_compile_options(-Wall -Wno-trigraphs -Wno-unused-function)

    if(CMAKE_BUILD_TYPE STREQUAL "Release" OR NOT CMAKE_BUILD_TYPE)
        add_compile_options(-O3)
    endif()

    check_c_compiler_flag(-fweb COMPILER_HAS_FWEB)
    check_c_compiler_flag(-frename-registers COMPILER_HAS_FRENAME)
    check_c_compiler_flag(-fno-asynchronous-unwind-tables COMPILER_HAS_NO_ASYNC_UNWIND)
    check_c_compiler_flag(-fno-ident COMPILER_HAS_NO_IDENT)

    if(COMPILER_HAS_FWEB)
        add_compile_options(-fweb)
    endif()
    if(COMPILER_HAS_FRENAME)
        add_compile_options(-frename-registers)
    endif()
    if(COMPILER_HAS_NO_ASYNC_UNWIND)
        add_compile_options(-fno-asynchronous-unwind-tables)
    endif()
    if(COMPILER_HAS_NO_IDENT)
        add_compile_options(-fno-ident)
    endif()
endif()

if(QUAKERAY_PLATFORM_LINUX)
    link_libraries(m dl pthread)
endif()

if(QR_ENABLE_SANITIZERS AND NOT MSVC)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=address,undefined)
endif()

# ============================================================================
# Codec compile definitions
# ============================================================================
function(_add_codec_define opt name)
    if(${opt})
        add_compile_definitions(${name})
    endif()
endfunction()

_add_codec_define(USE_CODEC_MP3    USE_CODEC_MP3)
_add_codec_define(USE_CODEC_VORBIS USE_CODEC_VORBIS)
_add_codec_define(USE_CODEC_WAVE   USE_CODEC_WAVE)
_add_codec_define(USE_CODEC_FLAC   USE_CODEC_FLAC)
_add_codec_define(USE_CODEC_OPUS   USE_CODEC_OPUS)
_add_codec_define(USE_CODEC_XMP    USE_CODEC_XMP)
_add_codec_define(USE_CODEC_UMX    USE_CODEC_UMX)
_add_codec_define(USE_CODEC_MIKMOD USE_CODEC_MIKMOD)
_add_codec_define(USE_CODEC_MODPLUG USE_CODEC_MODPLUG)

# ============================================================================
# Find Vulkan
#   On Windows, the project bundles vulkan-1.lib + headers in Windows/misc/
#   but prefer the system Vulkan SDK if installed.
# ============================================================================
if(QUAKERAY_PLATFORM_WINDOWS)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(VK_BUNDLED_LIB_DIR "${CMAKE_SOURCE_DIR}/Windows/misc/x64")
    else()
        set(VK_BUNDLED_LIB_DIR "${CMAKE_SOURCE_DIR}/Windows/misc/x86")
    endif()
    set(VK_BUNDLED_INC_DIR "${CMAKE_SOURCE_DIR}/Windows/misc/include")

    # Try system Vulkan SDK first, fall back to bundled
    find_package(Vulkan QUIET)
    if(NOT Vulkan_FOUND)
        message(STATUS "Vulkan SDK not found, using bundled Vulkan from Windows/misc/")
        add_library(Vulkan::Vulkan SHARED IMPORTED)
        set_target_properties(Vulkan::Vulkan PROPERTIES
            IMPORTED_LOCATION "${VK_BUNDLED_LIB_DIR}/vulkan-1.lib"
            INTERFACE_INCLUDE_DIRECTORIES "${VK_BUNDLED_INC_DIR}"
        )
        set(Vulkan_FOUND TRUE)
    endif()
else()
    find_package(Vulkan REQUIRED)
endif()

# ============================================================================
# SDL2 — bundled on Windows
# ============================================================================
if(QUAKERAY_PLATFORM_WINDOWS)
    set(SDL2_ROOT "${CMAKE_SOURCE_DIR}/Windows/SDL2")
    set(SDL2_INCLUDE_DIR "${SDL2_ROOT}/include")

    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(SDL2_LIB_DIR "${SDL2_ROOT}/lib64")
    else()
        set(SDL2_LIB_DIR "${SDL2_ROOT}/lib")
    endif()

    # SDL2.lib is an import library for SDL2.dll
    add_library(SDL2::SDL2 SHARED IMPORTED)
    set_target_properties(SDL2::SDL2 PROPERTIES
        IMPORTED_LOCATION "${SDL2_LIB_DIR}/SDL2.dll"
        IMPORTED_IMPLIB   "${SDL2_LIB_DIR}/SDL2.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${SDL2_INCLUDE_DIR}"
    )

    # SDL2main.lib is a tiny static lib providing WinMain
    add_library(SDL2::SDL2main STATIC IMPORTED)
    set_target_properties(SDL2::SDL2main PROPERTIES
        IMPORTED_LOCATION "${SDL2_LIB_DIR}/SDL2main.lib"
    )
else()
    find_package(SDL2 REQUIRED)
endif()

# ============================================================================
# OpenAL Soft — vendored on Windows, the system library elsewhere
# ============================================================================
if(QUAKERAY_PLATFORM_WINDOWS)
    set(ALSOFT_UTILS          OFF CACHE BOOL "" FORCE)
    set(ALSOFT_EXAMPLES       OFF CACHE BOOL "" FORCE)
    set(ALSOFT_TESTS          OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL        OFF CACHE BOOL "" FORCE)
    set(ALSOFT_WERROR         OFF CACHE BOOL "" FORCE)
    set(ALSOFT_ENABLE_MODULES OFF CACHE BOOL "" FORCE)
    set(ALSOFT_EMBED_HRTF_DATA ON CACHE BOOL "" FORCE)

    get_directory_property(QUAKERAY_COMPILE_OPTIONS COMPILE_OPTIONS)
    set_directory_properties(PROPERTIES COMPILE_OPTIONS "")
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
    add_subdirectory(third_party/openal-soft)
    set_directory_properties(PROPERTIES COMPILE_OPTIONS "${QUAKERAY_COMPILE_OPTIONS}")
else()
    find_package(OpenAL REQUIRED)
endif()

# ============================================================================
# Windows bundled codec libraries
# ============================================================================
if(QUAKERAY_PLATFORM_WINDOWS)
    set(CODECS_ROOT "${CMAKE_SOURCE_DIR}/Windows/codecs")

    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(CODECS_LIB_DIR "${CODECS_ROOT}/x64")
    else()
        set(CODECS_LIB_DIR "${CODECS_ROOT}/x86")
    endif()
    set(CODECS_INC_DIR "${CODECS_ROOT}/include")

    # Helper: create an imported DLL library from bundled .lib (import lib) + .dll
    function(_add_codec_dll target_name lib_file dll_file)
        add_library(${target_name} SHARED IMPORTED)
        set_target_properties(${target_name} PROPERTIES
            IMPORTED_LOCATION "${CODECS_LIB_DIR}/${dll_file}"
            IMPORTED_IMPLIB   "${CODECS_LIB_DIR}/${lib_file}"
            INTERFACE_INCLUDE_DIRECTORIES "${CODECS_INC_DIR}"
        )
    endfunction()

    if(USE_CODEC_MP3)
        _add_codec_dll(codec::mad "libmad.lib" "libmad-0.dll")
    endif()
    if(USE_CODEC_VORBIS)
        _add_codec_dll(codec::vorbis     "libvorbis.lib"      "libvorbis-0.dll")
        _add_codec_dll(codec::vorbisfile "libvorbisfile.lib"  "libvorbisfile-3.dll")
        _add_codec_dll(codec::ogg        "libogg.lib"         "libogg-0.dll")
    endif()
    if(USE_CODEC_FLAC)
        _add_codec_dll(codec::FLAC "libFLAC.lib" "libFLAC-8.dll")
    endif()
    if(USE_CODEC_OPUS)
        _add_codec_dll(codec::opus     "libopus.lib"     "libopus-0.dll")
        _add_codec_dll(codec::opusfile "libopusfile.lib" "libopusfile-0.dll")
    endif()
    if(USE_CODEC_XMP)
        _add_codec_dll(codec::xmp "libxmp.lib" "libxmp.dll")
    endif()
    if(USE_CODEC_MIKMOD)
        _add_codec_dll(codec::mikmod "libmikmod.lib" "libmikmod-3.dll")
    endif()
endif()

# ============================================================================
# NVRHI — NVIDIA RHI, used by the renderer (Vulkan backend)
# ============================================================================
# qray keeps creating the instance, the device and the queues itself, and the
# RHI layer wraps those handles, so only the Vulkan backend is built here.
# The D3D11 and D3D12 backends (and their fetched headers) stay off.
option(NVRHI_BUILD_SHARED "Build NVRHI as a shared library" OFF)
option(NVRHI_INSTALL "Generate install rules for NVRHI" OFF)
option(NVRHI_WITH_VULKAN "Build the NVRHI Vulkan backend" ON)
option(NVRHI_WITH_DX11 "Build the NVRHI D3D11 backend" OFF)
option(NVRHI_WITH_DX12 "Build the NVRHI D3D12 backend" OFF)
option(NVRHI_WITH_VALIDATION "Build the NVRHI validation layer" ON)
option(NVRHI_FETCH_VULKAN_HEADERS "Fetch Vulkan-Headers instead of using the located Vulkan headers" OFF)

# The NVRHI Vulkan backend is written against Vulkan-Hpp, needs vulkan.hpp and
# refuses Vulkan headers older than 1.4.318; the bundled headers in
# Windows/misc/include (VK_HEADER_VERSION 182) provide neither.
if(NOT NVRHI_FETCH_VULKAN_HEADERS AND NOT EXISTS "${Vulkan_INCLUDE_DIR}/vulkan/vulkan.hpp")
    message(FATAL_ERROR
        "NVRHI needs the Vulkan SDK headers (vulkan.hpp, VK_HEADER_VERSION >= 318). "
        "Install the Vulkan SDK and make sure VULKAN_SDK is visible when configuring, "
        "or configure with -DNVRHI_FETCH_VULKAN_HEADERS=ON.")
endif()

# NVRHI strips /W[0-4] from CMAKE_CXX_FLAGS and appends /W4 /MP. Those edits are
# confined to the NVRHI directory scope, so the strict host flags below are not
# affected; only NVRHI's own targets get its warnings.
add_subdirectory(third_party/nvrhi)

# ============================================================================
# Jolt Physics — vendored rigid-body & ragdoll physics engine (MIT)
# ============================================================================
set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
set(DOUBLE_PRECISION OFF CACHE BOOL "" FORCE)
set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(CROSS_PLATFORM_DETERMINISTIC OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
set(CPP_EXCEPTIONS_ENABLED ON CACHE BOOL "" FORCE)
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_AVX OFF CACHE BOOL "" FORCE)
set(USE_AVX2 OFF CACHE BOOL "" FORCE)
set(USE_LZCNT OFF CACHE BOOL "" FORCE)
set(USE_TZCNT OFF CACHE BOOL "" FORCE)
set(USE_F16C OFF CACHE BOOL "" FORCE)
set(USE_FMADD OFF CACHE BOOL "" FORCE)
if(QR_ENABLE_SANITIZERS AND NOT MSVC)
    set(DISABLE_CUSTOM_ALLOCATOR ON CACHE BOOL "" FORCE)
else()
    set(DISABLE_CUSTOM_ALLOCATOR OFF CACHE BOOL "" FORCE)
endif()

add_subdirectory(third_party/JoltPhysics/Build)
if(MSVC)
    target_compile_options(Jolt PRIVATE /W0 /WX-)
else()
    target_compile_options(Jolt PRIVATE -w)
endif()

# ============================================================================
# qray renderer — vendored
# ============================================================================
# The renderer source lives in the renderer/ subdirectory and is built as a
# static library linked into quakeray. The public QR_* API remains an internal
# interface (QR_STATIC is defined in renderer/CMakeLists.txt).
set(QR_BUILD_AUDIO ON CACHE BOOL "Build the QuakeRaySDK OpenAL Soft acoustics/HRTF library" FORCE)
add_subdirectory(renderer)

message(STATUS "qray renderer: vendored (static, built from renderer/)")

# ============================================================================
# libyaml — vendored YAML parser (used by rt_material.c for qray.materials.yaml)
# ============================================================================
# Parser-only subset (dumper/emitter/writer are emit-only and excluded).
# Built as a separate static lib so the strict /W4 /WX C flags don't apply to
# third-party code. YAML_DECLARE_STATIC avoids dllimport on MSVC.
add_library(libyaml STATIC
    third_party/libyaml/src/api.c
    third_party/libyaml/src/reader.c
    third_party/libyaml/src/scanner.c
    third_party/libyaml/src/parser.c
    third_party/libyaml/src/loader.c
)
target_include_directories(libyaml PUBLIC ${CMAKE_SOURCE_DIR}/third_party/libyaml/include)
target_compile_definitions(libyaml PUBLIC YAML_DECLARE_STATIC)
target_compile_definitions(libyaml PRIVATE HAVE_CONFIG_H)

if(MSVC)
    target_compile_options(libyaml PRIVATE /W1 /WX-)
else()
    target_compile_options(libyaml PRIVATE -w)
endif()

# ============================================================================
# Dear ImGui — vendored immediate-mode GUI (MIT)
# ============================================================================
# Core + the SDL2 input backend. The render backend is our own
# (Quake/qr_gui.cpp): ImGui draw lists are uploaded through the renderer's
# rasterizer, so ImGui's own Vulkan backend and pipelines are not used.
# Built as a separate static lib so the strict /W4 /WX C flags don't apply.
add_library(imgui STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_sdl2.cpp
)
target_include_directories(imgui PUBLIC
    ${CMAKE_SOURCE_DIR}/third_party/imgui
    ${CMAKE_SOURCE_DIR}/third_party/imgui/backends
)

if(MSVC)
    target_compile_options(imgui PRIVATE /W3 /WX- /EHsc)
else()
    target_compile_options(imgui PRIVATE -w)
endif()

target_link_libraries(imgui PUBLIC SDL2::SDL2)

# ============================================================================
# Offline procedural SSDR rig baker (MDL / MD3 -> .qrig)
# ============================================================================
add_executable(qrig_baker
    tools/qrig_baker.cpp
    Quake/qr_monster_rules.c
)
target_compile_features(qrig_baker PRIVATE cxx_std_20)
target_include_directories(qrig_baker PRIVATE
    ${CMAKE_SOURCE_DIR}/Quake
    ${CMAKE_SOURCE_DIR}/renderer/Include
)
target_compile_definitions(qrig_baker PRIVATE QR_STATIC)
if(MSVC)
    target_compile_options(qrig_baker PRIVATE /W4 /EHsc)
else()
    target_compile_options(qrig_baker PRIVATE -Wall -Wextra)
endif()
target_link_libraries(qrig_baker PRIVATE qray::dismember libyaml)
if(NOT WIN32)
    target_link_libraries(qrig_baker PRIVATE m)
endif()

# ============================================================================
# Source files
# ============================================================================

# --- Core sources ---
set(CORE_SOURCES
    Quake/bgmusic.c
    Quake/cfgfile.c
    Quake/chase.c
    Quake/cl_demo.c
    Quake/cl_input.c
    Quake/cl_main.c
    Quake/cl_parse.c
    Quake/cl_tent.c
    Quake/cmd.c
    Quake/common.c
    Quake/console.c
    Quake/crc.c
    Quake/cursor.c
    Quake/cvar.c
    Quake/gl_draw.c
    Quake/gl_fog.c
    Quake/gl_heap.c
    Quake/gl_mesh.c
    Quake/gl_model.c
    Quake/gl_refrag.c
    Quake/gl_rlight.c
    Quake/gl_rmain.c
    Quake/gl_rmisc.c
    Quake/gl_screen.c
    Quake/gl_sky.c
    Quake/gl_texmgr.c
    Quake/gl_warp.c
    Quake/host.c
    Quake/host_cmd.c
    Quake/image.c
    Quake/json.c
    Quake/keys.c
    Quake/mathlib.c
    Quake/mdfour.c
    Quake/mem.c
    Quake/menu.c
    Quake/miniz.c
    Quake/observer.c
    Quake/palette.c
    Quake/photocam.c
    Quake/pr_cmds.c
    Quake/pr_edict.c
    Quake/pr_exec.c
    Quake/pr_ext.c
    Quake/r_alias.c
    Quake/r_brush.c
    Quake/r_fluid_fx.c
    Quake/r_fluid_fx_math.c
    Quake/r_gpu_part.c
    Quake/r_map_media.c
    Quake/r_part.c
    Quake/r_part_fte.c
    Quake/r_pinned_nails.c
    Quake/r_pinned_nails_math.c
    Quake/r_smoke.c
    Quake/r_sprite.c
    Quake/r_world.c
    Quake/rt_dtal_debug.cpp
    Quake/rt_dtal_groups.c
    Quake/rt_dtal_lod.c
    Quake/rt_light_admit.c
    Quake/rt_light_volume_local.c
    Quake/rt_idtech8_policy.c
    Quake/rt_material.c
    Quake/rt_lights.c
    Quake/rt_distortions.c
    Quake/rt_effects.c
    Quake/rt_effects_bridge.cpp
    Quake/rt_weapon_fx.c
    Quake/rt_weapons.c
    Quake/rt_wpn_calib.c
    Quake/rt_pkz.c
    Quake/rt_stats_gui.c
    Quake/qr_gpu_context.cpp
    Quake/qr_monster_rules.c
    Quake/qr_physics_host.c
    Quake/qr_resources.c
    Quake/qr_spatial_adapter.cpp
    Quake/qr_gui.cpp
    Quake/sbar.c
    Quake/snd_acoustics.c
    Quake/snd_codec.c
    Quake/snd_dma.c
    Quake/snd_mem.c
    Quake/snd_openal.c
    Quake/snd_wave.c
    Quake/strlcat.c
    Quake/strlcpy.c
    Quake/sv_gibs.c
    Quake/sv_main.c
    Quake/sv_move.c
    Quake/sv_phys.c
    Quake/sv_user.c
    Quake/tasks.c
    Quake/view.c
    Quake/wad.c
    Quake/world.c
)

# --- SDL layer ---
set(SDL_SOURCES
    Quake/cd_sdl.c
    Quake/gl_vidsdl.c
    Quake/in_sdl.c
    Quake/main_sdl.c
    Quake/sys_info.c
)

# --- Networking ---
set(NET_COMMON_SOURCES
    Quake/net_dgrm.c
    Quake/net_loop.c
    Quake/net_main.c
)

# --- Codec sources ---
set(CODEC_SOURCES)
if(USE_CODEC_MP3)
    list(APPEND CODEC_SOURCES Quake/snd_mp3.c Quake/snd_mp3tag.c)
endif()
if(USE_CODEC_VORBIS)
    list(APPEND CODEC_SOURCES Quake/snd_vorbis.c)
endif()
if(USE_CODEC_FLAC)
    list(APPEND CODEC_SOURCES Quake/snd_flac.c)
endif()
if(USE_CODEC_OPUS)
    list(APPEND CODEC_SOURCES Quake/snd_opus.c)
endif()
if(USE_CODEC_XMP)
    list(APPEND CODEC_SOURCES Quake/snd_xmp.c)
endif()
if(USE_CODEC_MIKMOD)
    list(APPEND CODEC_SOURCES Quake/snd_mikmod.c)
endif()
if(USE_CODEC_MODPLUG)
    list(APPEND CODEC_SOURCES Quake/snd_modplug.c)
endif()
if(USE_CODEC_UMX)
    list(APPEND CODEC_SOURCES Quake/snd_umx.c)
endif()

# --- Platform-specific sources (matching vcxproj for Windows) ---
if(QUAKERAY_PLATFORM_WINDOWS)
    set(PLATFORM_SOURCES
        Quake/net_win.c
        Quake/net_wins.c
        Quake/net_wipx.c
        Quake/pl_win.c
        Quake/sys_sdl_win.c
    )
    set(PLATFORM_RESOURCE Windows/QuakeRay.rc)
elseif(QUAKERAY_PLATFORM_LINUX)
    set(PLATFORM_SOURCES
        Quake/net_bsd.c
        Quake/net_udp.c
        Quake/pl_linux.c
        Quake/sys_sdl_unix.c
    )
    set(PLATFORM_RESOURCE "")
elseif(QUAKERAY_PLATFORM_MACOS)
    set(PLATFORM_SOURCES
        Quake/net_bsd.c
        Quake/net_udp.c
        Quake/pl_osx.m
        Quake/sys_sdl_unix.c
    )
    set(PLATFORM_RESOURCE "")
endif()

# --- mimalloc (optional) ---
set(MIMALLOC_SOURCES)
if(ENABLE_MIMALLOC)
    file(GLOB MIMALLOC_FILES Quake/mimalloc/*.c)
    list(FILTER MIMALLOC_FILES EXCLUDE REGEX ".*alloc-override-osx\\.c$")
    set(MIMALLOC_SOURCES ${MIMALLOC_FILES})
    add_compile_definitions(USE_MIMALLOC)
endif()

# ============================================================================
# Combine all sources
# ============================================================================
set(ALL_SOURCES
    ${CORE_SOURCES}
    ${SDL_SOURCES}
    ${NET_COMMON_SOURCES}
    ${CODEC_SOURCES}
    ${PLATFORM_SOURCES}
    ${MIMALLOC_SOURCES}
)

if(PLATFORM_RESOURCE)
    list(APPEND ALL_SOURCES ${PLATFORM_RESOURCE})
endif()

# ============================================================================
# Create executable
# ============================================================================
add_executable(quakeray ${ALL_SOURCES})

# ============================================================================
# Include directories
# ============================================================================
target_include_directories(quakeray PRIVATE
    ${CMAKE_SOURCE_DIR}/Quake
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}/renderer/Source
)

if(QUAKERAY_PLATFORM_WINDOWS)
    target_include_directories(quakeray PRIVATE
        ${CODECS_INC_DIR}
        ${SDL2_INCLUDE_DIR}
    )
endif()

# ============================================================================
# Compile definitions (per-target)
# ============================================================================
target_compile_definitions(quakeray PRIVATE
    $<$<CONFIG:Debug>:_DEBUG>
    $<$<CONFIG:Release>:NDEBUG>
    # The vendored qray renderer is linked statically: QRAPI must be empty.
    QR_STATIC
)

if(QUAKERAY_PLATFORM_WINDOWS)
    target_compile_definitions(quakeray PRIVATE WIN32 _WINDOWS)
elseif(QUAKERAY_PLATFORM_LINUX)
    target_compile_definitions(quakeray PRIVATE LINUX)
endif()

# MSVC Release: /GS- (no buffer security check)
if(MSVC)
    target_compile_options(quakeray PRIVATE $<$<CONFIG:Release>:/GS->)
endif()

# ============================================================================
# Link libraries
# ============================================================================
target_link_libraries(quakeray PRIVATE Vulkan::Vulkan)
target_link_libraries(quakeray PRIVATE renderer)
target_link_libraries(quakeray PRIVATE qray::profiler_overlay)
target_link_libraries(quakeray PRIVATE qray::audio)
target_link_libraries(quakeray PRIVATE libyaml)
target_link_libraries(quakeray PRIVATE imgui)
target_link_libraries(quakeray PRIVATE qray::physics)
target_link_libraries(quakeray PRIVATE OpenAL::OpenAL)

option(BUILD_AUDIO_TESTS "Build sound regression tests" OFF)
if(BUILD_AUDIO_TESTS OR QR_BUILD_TESTS)
    enable_testing()
    add_executable(audio_regression Misc/audio_regression.c)
    target_link_libraries(audio_regression PRIVATE qray::audio)
    if(NOT WIN32)
        target_link_libraries(audio_regression PRIVATE m)
    endif()
    add_test(NAME audio_regression COMMAND audio_regression)
    set_tests_properties(audio_regression PROPERTIES ENVIRONMENT "ALSOFT_DRIVERS=null")
    add_custom_command(TARGET audio_regression POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:audio_regression>/hrtf"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/renderer/Assets/audio/quakeray-neutral.mhr"
            "$<TARGET_FILE_DIR:audio_regression>/hrtf/quakeray-neutral.mhr"
        COMMENT "Copying neutral HRTF dataset for audio_regression"
    )
    if(WIN32)
        add_custom_command(TARGET audio_regression POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:OpenAL>" "$<TARGET_FILE_DIR:audio_regression>"
        )
    endif()
endif()

if(QUAKERAY_PLATFORM_WINDOWS)
    target_link_libraries(quakeray PRIVATE SDL2::SDL2 SDL2::SDL2main)
else()
    target_link_libraries(quakeray PRIVATE SDL2::SDL2)
endif()

# ============================================================================
# Tests
# ============================================================================
if(BUILD_TESTING)
    find_package(Threads REQUIRED)

    add_executable(task_runtime_tests
        tests/task_runtime_tests.cpp
        Quake/tasks.c
    )
    target_include_directories(task_runtime_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/shared
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    if(QUAKERAY_PLATFORM_WINDOWS)
        target_include_directories(task_runtime_tests PRIVATE ${SDL2_INCLUDE_DIR})
    endif()
    target_compile_definitions(task_runtime_tests PRIVATE
        $<$<CONFIG:Debug>:_DEBUG>
        $<$<CONFIG:Release>:NDEBUG>
        QR_TASKS_TEST_HOOKS
        SDL_MAIN_HANDLED
    )
    target_compile_features(task_runtime_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(task_runtime_tests PRIVATE /W4 /EHsc)
    else()
        target_compile_options(task_runtime_tests PRIVATE -Wall -Wextra)
    endif()
    target_link_libraries(task_runtime_tests PRIVATE SDL2::SDL2 Threads::Threads)
    add_test(NAME task_runtime_tests COMMAND task_runtime_tests)
    set_tests_properties(task_runtime_tests PROPERTIES TIMEOUT 30)

    add_executable(render_ownership_tests tests/render_ownership_tests.cpp)
    target_include_directories(render_ownership_tests PRIVATE ${CMAKE_SOURCE_DIR}/shared)
    target_compile_features(render_ownership_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(render_ownership_tests PRIVATE /W4 /EHsc)
    else()
        target_compile_options(render_ownership_tests PRIVATE -Wall -Wextra)
    endif()
    target_link_libraries(render_ownership_tests PRIVATE Threads::Threads)
    add_test(NAME render_ownership_tests COMMAND render_ownership_tests)
    set_tests_properties(render_ownership_tests PROPERTIES TIMEOUT 30)

    add_executable(prof_window_tests tests/prof_window_tests.cpp)
    target_include_directories(prof_window_tests PRIVATE ${CMAKE_SOURCE_DIR}/shared)
    target_link_libraries(prof_window_tests PRIVATE Threads::Threads)
    add_test(NAME prof_window_tests COMMAND prof_window_tests)
    set_tests_properties(prof_window_tests PROPERTIES TIMEOUT 30)

    add_executable(frame_timing_tests tests/frame_timing_tests.cpp)
    target_include_directories(frame_timing_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/renderer/Source
        ${CMAKE_SOURCE_DIR}/renderer/Include
        ${CMAKE_SOURCE_DIR}/shared
    )
    target_link_libraries(frame_timing_tests PRIVATE Vulkan::Vulkan)
    target_compile_definitions(frame_timing_tests PRIVATE QR_STATIC)
    add_test(NAME frame_timing_tests COMMAND frame_timing_tests)

    add_executable(rt_lighting_tests
        tests/rt_lighting_tests.c
        Quake/rt_dtal_groups.c
        Quake/rt_dtal_lod.c
    )
    target_include_directories(rt_lighting_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/shared
        ${CMAKE_SOURCE_DIR}/renderer/Source
    )
    target_link_libraries(rt_lighting_tests PRIVATE qray_alias)

    if(MSVC)
        target_compile_options(rt_lighting_tests PRIVATE /W4)
    else()
        target_compile_options(rt_lighting_tests PRIVATE -Wall -Wextra)
    endif()

    add_test(NAME rt_lighting_tests COMMAND rt_lighting_tests)

    add_executable(rt_light_admit_tests
        tests/rt_light_admit_tests.c
        Quake/rt_light_admit.c
    )
    target_include_directories(rt_light_admit_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )

    if(MSVC)
        target_compile_options(rt_light_admit_tests PRIVATE /W4)
    else()
        target_compile_options(rt_light_admit_tests PRIVATE -Wall -Wextra)
    endif()

    add_test(NAME rt_light_admit_tests COMMAND rt_light_admit_tests)

    add_executable(rt_alias_instancing_tests
        tests/rt_alias_instancing_tests.c
    )
    target_include_directories(rt_alias_instancing_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(rt_alias_instancing_tests PRIVATE QR_STATIC)

    if(MSVC)
        target_compile_options(rt_alias_instancing_tests PRIVATE /W4)
    else()
        target_compile_options(rt_alias_instancing_tests PRIVATE -Wall -Wextra)
    endif()

    add_test(NAME rt_alias_instancing_tests COMMAND rt_alias_instancing_tests)

    add_executable(rt_idtech8_policy_tests
        tests/rt_idtech8_policy_tests.c
        Quake/rt_idtech8_policy.c
    )
    target_include_directories(rt_idtech8_policy_tests PRIVATE ${CMAKE_SOURCE_DIR}/Quake)

    if(MSVC)
        target_compile_options(rt_idtech8_policy_tests PRIVATE /W4)
    else()
        target_compile_options(rt_idtech8_policy_tests PRIVATE -Wall -Wextra)
        target_link_libraries(rt_idtech8_policy_tests PRIVATE m)
    endif()

    # The source tree is the argument: the suite checks the shipped and benchmark configs against
    # the cvar defaults of gl_vidsdl.c and the menu exposure of the final gather.
    add_test(NAME rt_idtech8_policy_tests COMMAND rt_idtech8_policy_tests ${CMAKE_SOURCE_DIR})
    set_tests_properties(rt_idtech8_policy_tests PROPERTIES TIMEOUT 30)

    add_executable(vid_texfilter_tests
        tests/vid_texfilter_tests.c
    )
    target_include_directories(vid_texfilter_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/shared
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(vid_texfilter_tests PRIVATE QR_STATIC)

    if(MSVC)
        target_compile_options(vid_texfilter_tests PRIVATE /W4)
    else()
        target_compile_options(vid_texfilter_tests PRIVATE -Wall -Wextra)
    endif()

    add_test(NAME vid_texfilter_tests COMMAND vid_texfilter_tests)

    add_executable(menu_options_tests
        tests/menu_options_tests.c
    )
    target_include_directories(menu_options_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/shared
    )

    if(MSVC)
        target_compile_options(menu_options_tests PRIVATE /W4)
    else()
        target_compile_options(menu_options_tests PRIVATE -Wall -Wextra)
        target_link_libraries(menu_options_tests PRIVATE m)
    endif()

    add_test(NAME menu_options_tests COMMAND menu_options_tests)

    add_executable(rt_effects_defaults_tests
        tests/rt_effects_defaults_tests.c
    )
    target_include_directories(rt_effects_defaults_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(rt_effects_defaults_tests PRIVATE QR_STATIC)

    if(MSVC)
        target_compile_options(rt_effects_defaults_tests PRIVATE /W4)
    else()
        target_compile_options(rt_effects_defaults_tests PRIVATE -Wall -Wextra)
        target_link_libraries(rt_effects_defaults_tests PRIVATE m)
    endif()

    add_test(NAME rt_effects_defaults_tests COMMAND rt_effects_defaults_tests ${CMAKE_SOURCE_DIR})

    add_executable(rt_cosmic_sky_tests
        tests/rt_cosmic_sky_tests.c
    )
    target_include_directories(rt_cosmic_sky_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/shared
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(rt_cosmic_sky_tests PRIVATE QR_STATIC)

    if(MSVC)
        target_compile_options(rt_cosmic_sky_tests PRIVATE /W4)
    else()
        target_compile_options(rt_cosmic_sky_tests PRIVATE -Wall -Wextra)
    endif()

    add_test(NAME rt_cosmic_sky_tests COMMAND rt_cosmic_sky_tests)

    add_executable(rt_phase12_fastpath_tests
        tests/rt_phase12_fastpath_tests.c
    )
    target_include_directories(rt_phase12_fastpath_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/shared
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(rt_phase12_fastpath_tests PRIVATE QR_STATIC)

    if(MSVC)
        target_compile_options(rt_phase12_fastpath_tests PRIVATE /W4)
    else()
        target_compile_options(rt_phase12_fastpath_tests PRIVATE -Wall -Wextra)
    endif()

    add_test(NAME rt_phase12_fastpath_tests COMMAND rt_phase12_fastpath_tests)

    add_executable(viewmodel_math_tests
        tests/viewmodel_math_tests.c
    )
    target_include_directories(viewmodel_math_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/shared
    )
    if(MSVC)
        target_compile_options(viewmodel_math_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(viewmodel_math_tests PRIVATE -Wall -Wextra -Werror)
        target_link_libraries(viewmodel_math_tests PRIVATE m)
    endif()
    add_test(NAME viewmodel_math_tests COMMAND viewmodel_math_tests)
    set_tests_properties(viewmodel_math_tests PROPERTIES TIMEOUT 30)

    add_executable(gui_draw_tests
        tests/gui_draw_tests.cpp
        Quake/qr_gui.cpp
        renderer/Source/Profiler/Profiler.cpp
        renderer/Source/Profiler/ProfilerCsv.cpp
        renderer/Source/Profiler/ProfilerSnapshot.cpp
        renderer/Source/Profiler/ProfilerOverlayImGui.cpp
    )
    target_compile_features(gui_draw_tests PRIVATE cxx_std_20)
    target_include_directories(gui_draw_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
        ${CMAKE_SOURCE_DIR}/renderer/Source/Profiler
    )
    target_compile_definitions(gui_draw_tests PRIVATE QR_STATIC SDL_MAIN_HANDLED)
    find_package(Threads REQUIRED)
    target_link_libraries(gui_draw_tests PRIVATE imgui Threads::Threads)
    if(MSVC)
        target_compile_options(gui_draw_tests PRIVATE /W4 /EHsc)
    endif()
    add_test(NAME gui_draw_tests COMMAND gui_draw_tests)
    set_tests_properties(gui_draw_tests PROPERTIES TIMEOUT 30)

    add_executable(qr_spatial_adapter_tests
        tests/qr_spatial_adapter_tests.cpp
        Quake/qr_spatial_adapter.cpp
        Quake/rt_light_volume_local.c
    )
    target_compile_features(qr_spatial_adapter_tests PRIVATE cxx_std_20)
    target_include_directories(qr_spatial_adapter_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(qr_spatial_adapter_tests PRIVATE QR_STATIC)
    if(MSVC)
        target_compile_options(qr_spatial_adapter_tests PRIVATE /W4 /EHsc)
    else()
        target_compile_options(qr_spatial_adapter_tests PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME qr_spatial_adapter_tests COMMAND qr_spatial_adapter_tests)
    set_tests_properties(qr_spatial_adapter_tests PROPERTIES TIMEOUT 30)

    add_executable(gpu_particle_adapter_tests
        tests/gpu_particle_adapter_tests.cpp
        Quake/qr_spatial_adapter.cpp
        Quake/r_map_media.c
    )
    target_compile_features(gpu_particle_adapter_tests PRIVATE cxx_std_20)
    target_include_directories(gpu_particle_adapter_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(gpu_particle_adapter_tests PRIVATE QR_STATIC)
    add_test(NAME gpu_particle_adapter_tests COMMAND gpu_particle_adapter_tests)
    set_tests_properties(gpu_particle_adapter_tests PROPERTIES TIMEOUT 30)

    add_executable(rt_effects_config_tests
        tests/rt_effects_config_tests.cpp
        Quake/rt_effects_bridge.cpp
    )
    target_compile_features(rt_effects_config_tests PRIVATE cxx_std_20)
    target_include_directories(rt_effects_config_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(rt_effects_config_tests PRIVATE QR_STATIC)
    add_test(NAME rt_effects_config_tests COMMAND rt_effects_config_tests)
    set_tests_properties(rt_effects_config_tests PROPERTIES TIMEOUT 30)

    add_executable(pinned_nails_tests
        tests/pinned_nails_tests.cpp
        Quake/r_pinned_nails_math.c
    )
    target_compile_features(pinned_nails_tests PRIVATE cxx_std_20)
    target_include_directories(pinned_nails_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(pinned_nails_tests PRIVATE QR_STATIC)
    add_test(NAME pinned_nails_tests COMMAND pinned_nails_tests)
    set_tests_properties(pinned_nails_tests PROPERTIES TIMEOUT 30)

    add_executable(water_splash_tests
        tests/water_splash_tests.cpp
    )
    target_compile_features(water_splash_tests PRIVATE cxx_std_20)
    target_include_directories(water_splash_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
    )
    add_test(NAME water_splash_tests COMMAND water_splash_tests)
    set_tests_properties(water_splash_tests PROPERTIES TIMEOUT 30)

    add_executable(fluid_fx_tests
        tests/fluid_fx_tests.cpp
        Quake/r_fluid_fx_math.c
    )
    target_compile_features(fluid_fx_tests PRIVATE cxx_std_20)
    target_include_directories(fluid_fx_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(fluid_fx_tests PRIVATE QR_STATIC)
    if(MSVC)
        target_compile_options(fluid_fx_tests PRIVATE /W4 /EHsc)
    else()
        target_compile_options(fluid_fx_tests PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME fluid_fx_tests COMMAND fluid_fx_tests)
    set_tests_properties(fluid_fx_tests PROPERTIES TIMEOUT 30)

    add_executable(physics_world_tests
        tests/physics_world_tests.cpp
        Quake/qr_monster_rules.c
    )
    target_compile_features(physics_world_tests PRIVATE cxx_std_20)
    target_include_directories(physics_world_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(physics_world_tests PRIVATE QR_STATIC)
    target_link_libraries(physics_world_tests PRIVATE qray::physics libyaml)
    if(NOT WIN32)
        target_link_libraries(physics_world_tests PRIVATE m pthread)
    endif()
    add_test(NAME physics_world_tests COMMAND physics_world_tests)
    set_tests_properties(physics_world_tests PROPERTIES TIMEOUT 30)

    add_executable(rig_loader_tests
        tests/rig_loader_tests.cpp
        Quake/qr_monster_rules.c
    )
    target_compile_features(rig_loader_tests PRIVATE cxx_std_20)
    target_include_directories(rig_loader_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(rig_loader_tests PRIVATE QR_STATIC QR_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(rig_loader_tests PRIVATE qray::dismember libyaml)
    if(NOT WIN32)
        target_link_libraries(rig_loader_tests PRIVATE m)
    endif()
    add_test(NAME rig_loader_tests COMMAND rig_loader_tests)
    set_tests_properties(rig_loader_tests PROPERTIES TIMEOUT 30)

    add_executable(ragdoll_runtime_tests
        tests/ragdoll_runtime_tests.cpp
        Quake/qr_monster_rules.c
    )
    target_compile_features(ragdoll_runtime_tests PRIVATE cxx_std_20)
    target_include_directories(ragdoll_runtime_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(ragdoll_runtime_tests PRIVATE QR_STATIC)
    target_link_libraries(ragdoll_runtime_tests PRIVATE qray::physics libyaml)
    if(NOT WIN32)
        target_link_libraries(ragdoll_runtime_tests PRIVATE m pthread)
    endif()
    add_test(NAME ragdoll_runtime_tests COMMAND ragdoll_runtime_tests)
    set_tests_properties(ragdoll_runtime_tests PROPERTIES TIMEOUT 30)

    add_executable(dismemberment_tests
        tests/dismemberment_tests.cpp
        Quake/qr_monster_rules.c
    )
    target_compile_features(dismemberment_tests PRIVATE cxx_std_20)
    target_include_directories(dismemberment_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/Quake
        ${CMAKE_SOURCE_DIR}/renderer/Include
    )
    target_compile_definitions(dismemberment_tests PRIVATE
        QR_STATIC
        QR_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    target_link_libraries(dismemberment_tests PRIVATE qray::physics libyaml)
    if(NOT WIN32)
        target_link_libraries(dismemberment_tests PRIVATE m pthread)
    endif()
    add_test(NAME dismemberment_tests COMMAND dismemberment_tests)
    set_tests_properties(dismemberment_tests PROPERTIES TIMEOUT 30)
endif()

# ============================================================================
# Runtime assets
# ============================================================================
# Copy the ImGui font next to the executable.
add_custom_command(TARGET quakeray POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:quakeray>/fonts"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/third_party/imgui/fonts/Roboto-Regular.ttf"
        "$<TARGET_FILE_DIR:quakeray>/fonts/Roboto-Regular.ttf"
    COMMENT "Copying the GUI font"
)
add_custom_command(TARGET quakeray POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:quakeray>/hrtf"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/renderer/Assets/audio/quakeray-neutral.mhr"
        "$<TARGET_FILE_DIR:quakeray>/hrtf/quakeray-neutral.mhr"
    COMMENT "Copying neutral HRTF dataset"
)

if(QUAKERAY_PLATFORM_WINDOWS)
    target_link_libraries(quakeray PRIVATE ws2_32 winmm shell32 ole32)
elseif(QUAKERAY_PLATFORM_LINUX)
    target_link_libraries(quakeray PRIVATE m dl pthread)
elseif(QUAKERAY_PLATFORM_MACOS)
    target_link_libraries(quakeray PRIVATE m dl pthread)
endif()

# Codec libs
if(QUAKERAY_PLATFORM_WINDOWS)
    if(USE_CODEC_MP3)
        target_link_libraries(quakeray PRIVATE codec::mad)
    endif()
    if(USE_CODEC_VORBIS)
        target_link_libraries(quakeray PRIVATE codec::vorbisfile codec::vorbis codec::ogg)
    endif()
    if(USE_CODEC_FLAC)
        target_link_libraries(quakeray PRIVATE codec::FLAC)
    endif()
    if(USE_CODEC_OPUS)
        target_link_libraries(quakeray PRIVATE codec::opusfile codec::opus)
    endif()
    if(USE_CODEC_XMP)
        target_link_libraries(quakeray PRIVATE codec::xmp)
    endif()
    if(USE_CODEC_MIKMOD)
        target_link_libraries(quakeray PRIVATE codec::mikmod)
    endif()
else()
    if(USE_CODEC_MP3)
        find_library(MAD_LIB mad REQUIRED)
        target_link_libraries(quakeray PRIVATE ${MAD_LIB})
    endif()
    if(USE_CODEC_VORBIS)
        find_package(Vorbis REQUIRED)
        target_link_libraries(quakeray PRIVATE Vorbis::Vorbis Vorbis::Vorbisfile)
        find_package(OGG REQUIRED)
        target_link_libraries(quakeray PRIVATE OGG::OGG)
    endif()
    if(USE_CODEC_FLAC)
        find_package(FLAC REQUIRED)
        target_link_libraries(quakeray PRIVATE FLAC::FLAC)
    endif()
    if(USE_CODEC_OPUS)
        find_package(Opus REQUIRED)
        find_package(Opusfile REQUIRED)
        target_link_libraries(quakeray PRIVATE Opus::Opus Opusfile::Opusfile)
    endif()
    if(USE_CODEC_XMP)
        find_library(XMP_LIB xmp REQUIRED)
        target_link_libraries(quakeray PRIVATE ${XMP_LIB})
    endif()
    if(USE_CODEC_MIKMOD)
        find_library(MIKMOD_LIB mikmod REQUIRED)
        target_link_libraries(quakeray PRIVATE ${MIKMOD_LIB})
    endif()
endif()

# ============================================================================
# Windows: subsystem and resource file
# ============================================================================
if(QUAKERAY_PLATFORM_WINDOWS)
    set_target_properties(quakeray PROPERTIES
        WIN32_EXECUTABLE TRUE
    )
    if(MSVC)
        target_link_options(quakeray PRIVATE /SUBSYSTEM:WINDOWS)
        target_link_options(quakeray PRIVATE $<$<CONFIG:Debug>:/MAP>)
    endif()
endif()

# ============================================================================
# Post-build: copy DLLs (Windows)
# ============================================================================
if(QUAKERAY_PLATFORM_WINDOWS)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(DLL_CODEC_DIR "${CODECS_ROOT}/x64")
        set(DLL_SDL_DIR "${SDL2_ROOT}/lib64")
    else()
        set(DLL_CODEC_DIR "${CODECS_ROOT}/x86")
        set(DLL_SDL_DIR "${SDL2_ROOT}/lib")
    endif()

    # Codec DLLs
    set(CODEC_DLLS "")
    if(USE_CODEC_MP3)
        list(APPEND CODEC_DLLS "libmad-0.dll")
    endif()
    if(USE_CODEC_VORBIS)
        list(APPEND CODEC_DLLS "libvorbis-0.dll" "libvorbisfile-3.dll" "libogg-0.dll")
    endif()
    if(USE_CODEC_FLAC)
        list(APPEND CODEC_DLLS "libFLAC-8.dll")
    endif()
    if(USE_CODEC_OPUS)
        list(APPEND CODEC_DLLS "libopus-0.dll" "libopusfile-0.dll")
    endif()
    if(USE_CODEC_XMP)
        list(APPEND CODEC_DLLS "libxmp.dll")
    endif()
    if(USE_CODEC_MIKMOD)
        list(APPEND CODEC_DLLS "libmikmod-3.dll")
    endif()

    foreach(dll IN LISTS CODEC_DLLS)
        add_custom_command(TARGET quakeray POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${DLL_CODEC_DIR}/${dll}"
                "$<TARGET_FILE_DIR:quakeray>"
            COMMENT "Copying ${dll}..."
        )
    endforeach()

    # SDL2 DLL
    add_custom_command(TARGET quakeray POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${DLL_SDL_DIR}/SDL2.dll"
            "$<TARGET_FILE_DIR:quakeray>"
        COMMENT "Copying SDL2.dll..."
    )
    if(BUILD_TESTING)
        add_custom_command(TARGET task_runtime_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${DLL_SDL_DIR}/SDL2.dll"
                "$<TARGET_FILE_DIR:task_runtime_tests>"
            COMMENT "Copying SDL2.dll for task_runtime_tests..."
        )
    endif()

    # OpenAL Soft DLL
    add_custom_command(TARGET quakeray POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:OpenAL>"
            "$<TARGET_FILE_DIR:quakeray>"
        COMMENT "Copying OpenAL32.dll..."
    )

    if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
        add_custom_target(qray_deploy_fidelityfx ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:quakeray>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QR_FFX_VK_RUNTIME_DLL}"
                "$<TARGET_FILE_DIR:quakeray>"
            COMMENT "Copying amd_fidelityfx_vk.dll..."
            VERBATIM
        )
        add_dependencies(quakeray qray_deploy_fidelityfx)
    endif()
endif()
