cmake_minimum_required(VERSION 3.21)

# The game (USA, SLUS-21503) native PC port. Adapted from the Urban Reign port's top-level CMakeLists.txt
# (forks/urban-reign-recomp @2fa53c4); KAMITE_PORT_NOTES.md lists what changed.
project(Kamite LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# runtime/: the PS2Recomp runtime (EE/IOP/VU/GS emulation), recompiler and offline tools (LightVelox/PS2Recomp
# sotc-port ac9efa0 + the Urban Reign port's changes). thirdparty/: single files from other projects (its README.md).
option(KAMITE_BUILD_RECOMP "Build ps2_recomp from runtime/ps2xRecomp" OFF)
# runtime/ps2xTest holds the offline tools: vu1_recomp (VU1 microcode AOT), vu0_audit.
option(KAMITE_BUILD_TOOLS "Build the offline tools in runtime/ps2xTest (vu1_recomp...)" OFF)
# runtime/CMakeLists.txt (Urban's) reads these two names.
set(URBAN_BUILD_RECOMP ${KAMITE_BUILD_RECOMP})
set(URBAN_BUILD_TOOLS ${KAMITE_BUILD_TOOLS})

# A player release (Make Release.cmd; claude/release.md): no developer dump keys (F4 / F6 / F8 / F10 / Shift+F10), no
# F12 debugger key, no profilers or tracers (KAMITE_PC_SAMPLE, KAMITE_CALL_PROFILE, KAMITE_CALL_TRACE,
# KAMITE_FIND_COUNTERS). F2, test cases and the crash logs stay. Defined for GHR.exe's own code and the runtime only
# (src/CMakeLists.txt), so switching it does not recompile the generated game code; the built-in default GHR.ini gets
# the players' values (a window, no time limit).
option(KAMITE_RELEASE "Build a player release" OFF)
# The rate lab (src/kamite/rate_lab.h): a developer's check of every state at 30 and 60 FPS; never in K's or the players' builds.
option(KAMITE_RATE_LAB "Build the rate lab into GHR" OFF)

# In-game ImGui "Runtime Debugger" (threads, kernel, IOP/SIF, RPC history, GS, DMA, memory); F1 toggles it.
option(KAMITE_DEBUG_UI "Build the ImGui runtime debugger into GHR.exe" ON)
set(PS2X_ENABLE_DEBUG_UI ${KAMITE_DEBUG_UI} CACHE BOOL "" FORCE)
# FFmpeg MPEG decoder for the libmpeg HLE. OFF: ON downloads a prebuilt LGPL FFmpeg at configure time
# (runtime/ps2xRuntime/CMakeLists.txt, ExternalProject ffmpeg_external).
option(KAMITE_FFMPEG "Decode MPEG video with FFmpeg (downloads a prebuilt FFmpeg)" OFF)
set(PS2X_ENABLE_FFMPEG ${KAMITE_FFMPEG} CACHE BOOL "" FORCE)
# Controllers through SDL3 (downloads the SDL3 source at configure time; SDL3.dll goes next to GHR.exe): XInput,
# PlayStation, Switch and Steam controllers, vibration. OFF (or PS2X_SDL_INPUT=0 at run time): GLFW's gamepads.
option(KAMITE_SDL_INPUT "Read controllers through SDL3" ON)
set(PS2X_ENABLE_SDL_INPUT ${KAMITE_SDL_INPUT} CACHE BOOL "" FORCE)
# The renderer (src/kamite/render/gpu, on SDL_GPU). Builds SDL3 with its GPU and video subsystems and the shaders while the game
# builds (src/kamite/render/gpu/shaderc). Windows, Linux and Android.
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux" OR ANDROID)
    set(KAMITE_GPU_DEFAULT ON)
else()
    set(KAMITE_GPU_DEFAULT OFF)
endif()
option(KAMITE_GPU "The renderer (SDL_GPU)" ${KAMITE_GPU_DEFAULT})
set(PS2X_ENABLE_SDL_GPU ${KAMITE_GPU} CACHE BOOL "" FORCE)
# The swap's step 5: OpenGL ES 3.0 behind SDL_GPU's names (src/kamite/render/gpu/gpu_gles.*), the renderer's last fallback and the
# Graphics API "OpenGL ES (compatibility)"; SDL3 built with OpenGL ES and EGL (its own Khronos headers)
option(KAMITE_GLES "The new renderer's OpenGL ES 3.0 fallback" ${KAMITE_GPU})
set(PS2X_ENABLE_SDL_GLES ${KAMITE_GLES} CACHE BOOL "" FORCE)
set(KAMITE_GPU_SHADERC "" CACHE FILEPATH "A gpu_shaderc already built (the cloud kit's); empty: built here from shaderc")
# The launcher's Add to Steam button (a non-Steam shortcut with library art); not on Android.
if(ANDROID)
    set(KAMITE_STEAM_SHORTCUT_DEFAULT OFF)
else()
    set(KAMITE_STEAM_SHORTCUT_DEFAULT ON)
endif()
option(KAMITE_STEAM_SHORTCUT "Add to Steam in the launcher" ${KAMITE_STEAM_SHORTCUT_DEFAULT})
# Runtime logs: the normal ones stay, the very verbose ones (per-call function log tracker) are off.
set(PS2X_ENABLE_AGRESSIVE_LOGS OFF CACHE BOOL "" FORCE)
set(PS2X_ENABLE_SCCACHE OFF CACHE BOOL "" FORCE)

# GCC and Clang need the instruction set named before the runtime's SSE4.1 intrinsics compile (MSVC takes them as
# they are). SSE4.1 is the floor the Windows build already assumes (src/CMakeLists.txt KAMITE_ARCH); every x86-64 CPU
# the port runs on has it, the Steam Deck's Zen 2 included. No -mfma: the VU code must not contract into FMA.
if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    add_compile_options(-msse4.1)
endif()
# ARM64 (Android): the SSE intrinsics of the runtime, the port and the generated code go through sse2neon
# (thirdparty/sse2neon: its x86/ folder answers <immintrin.h> and friends), with x86's NaN rule for min / max. No FMA
# contraction anywhere: every ARM64 CPU has FMA and Clang contracts a * b + c by default, which an x86 build without
# -mfma never does, so the PS2's float results would drift from the PC's.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    include_directories(BEFORE "${CMAKE_SOURCE_DIR}/thirdparty/sse2neon/x86")
    add_compile_definitions(SSE2NEON_PRECISE_MINMAX=1)
    add_compile_options(-ffp-contract=off)
endif()
# Android: no stack canaries (the NDK's -fstack-protector-strong would check every generated function with a local array)
# and no frame pointer (a register more for the generated code); crash logs unwind by the tables.
if(ANDROID)
    add_compile_options(-fno-stack-protector -fomit-frame-pointer)
endif()

# No build machine's folders in the shipped binaries (issue #22's assert showed the builder's user folder): __FILE__
# (assert messages) relative to the repository, and GHR.exe naming its .pdb without its folder.
if(MSVC)
    file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}/" KAMITE_SOURCE_PREFIX)
    add_compile_options("/d1trimfile:${KAMITE_SOURCE_PREFIX}" "/d1trimfile:${CMAKE_SOURCE_DIR}/")
    add_link_options("/PDBALTPATH:%_PDB%")
else()
    add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=")
endif()

# The tests, run with ctest: runtime/ps2xRuntime/test (the vblank lock on simulated displays, issue #1; the audio's
# time-stretch on a PC below full speed, issue #5) and tests/unit (the operating-system layer's pure logic; also builds on
# its own, see tests/unit/CMakeLists.txt).
option(KAMITE_BUILD_TESTS "Build and register the tests (ctest)" OFF)
if(KAMITE_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(runtime EXCLUDE_FROM_ALL)
add_subdirectory(src)

if(KAMITE_BUILD_TESTS)
    add_subdirectory(tests/unit)
endif()

# The new renderer's shaders (src/kamite/render/gpu/shaders/shaders.txt) into gpu_shaders.h, with
# shaderc built from source (src/kamite/render/gpu/shaderc/shaderc.cmake); SPIR-V for Vulkan, and on Windows DXBC for
# D3D12 (SPIRV-Cross's HLSL through D3DCompile: src/kamite/render/gpu/shaderc/spirv_cross.cmake)
if(KAMITE_GPU AND TARGET kamite)
    if(KAMITE_GPU_SHADERC)
        set(KAMITE_GPU_SHADERC_EXE "${KAMITE_GPU_SHADERC}")
        set(KAMITE_GPU_SHADERC_DEP "")
    elseif(CMAKE_CROSSCOMPILING)
        # gpu_shaderc runs while the game builds, so it is the build machine's: tools/android/build_apk.py builds it first
        message(FATAL_ERROR "A cross build needs -DKAMITE_GPU_SHADERC=<gpu_shaderc built for this machine>")
    else()
        include("${CMAKE_SOURCE_DIR}/src/kamite/render/gpu/shaderc/shaderc.cmake")
        include("${CMAKE_SOURCE_DIR}/src/kamite/render/gpu/shaderc/spirv_cross.cmake")
        add_executable(gpu_shaderc EXCLUDE_FROM_ALL src/kamite/render/gpu/shaderc/gpu_shaderc.cpp)
        kamite_gpu_shaderc_link(gpu_shaderc)
        set_target_properties(gpu_shaderc PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools")
        set(KAMITE_GPU_SHADERC_EXE "$<TARGET_FILE:gpu_shaderc>")
        set(KAMITE_GPU_SHADERC_DEP gpu_shaderc)
    endif()
    # The portable toolchain links gpu_shaderc for /lib64/ld-linux-x86-64.so.2, which a Nix build has not: start it
    # through the host's glibc loader there, as build.py's host_command does (KAMITE_HOST_LOADER, else the Nix compiler's)
    set(KAMITE_GPU_SHADERC_LOADER "")
    if(KAMITE_LINUX_PORTABLE AND NOT KAMITE_GPU_SHADERC)
        set(KAMITE_GPU_SHADERC_LOADER "$ENV{KAMITE_HOST_LOADER}")
        if(NOT KAMITE_GPU_SHADERC_LOADER AND DEFINED ENV{NIX_CC} AND EXISTS "$ENV{NIX_CC}/nix-support/dynamic-linker")
            file(READ "$ENV{NIX_CC}/nix-support/dynamic-linker" KAMITE_GPU_SHADERC_LOADER)
            string(STRIP "${KAMITE_GPU_SHADERC_LOADER}" KAMITE_GPU_SHADERC_LOADER)
        endif()
        if(KAMITE_GPU_SHADERC_LOADER AND NOT EXISTS "${KAMITE_GPU_SHADERC_LOADER}")
            set(KAMITE_GPU_SHADERC_LOADER "")
        endif()
    endif()
    set(KAMITE_GPU_SHADER_DIR "${CMAKE_SOURCE_DIR}/src/kamite/render/gpu/shaders")
    set(KAMITE_GPU_SHADERS_H "${CMAKE_BINARY_DIR}/generated_gpu/kamite/render/gpu/gpu_shaders.h")
    file(GLOB KAMITE_GPU_SHADER_SOURCES CONFIGURE_DEPENDS "${KAMITE_GPU_SHADER_DIR}/*.glsl")
    add_custom_command(OUTPUT "${KAMITE_GPU_SHADERS_H}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/generated_gpu/kamite/render/gpu"
        COMMAND ${KAMITE_GPU_SHADERC_LOADER} "${KAMITE_GPU_SHADERC_EXE}" "${KAMITE_GPU_SHADER_DIR}/shaders.txt" "${KAMITE_GPU_SHADER_DIR}" "${KAMITE_GPU_SHADERS_H}"
        DEPENDS "${KAMITE_GPU_SHADER_DIR}/shaders.txt" ${KAMITE_GPU_SHADER_SOURCES} ${KAMITE_GPU_SHADERC_DEP}
        COMMENT "The new renderer's shaders (gpu_shaderc)" VERBATIM)
    add_custom_target(kamite_gpu_shaders DEPENDS "${KAMITE_GPU_SHADERS_H}")
    add_dependencies(kamite kamite_gpu_shaders)
    target_include_directories(kamite PRIVATE "${CMAKE_BINARY_DIR}/generated_gpu")
endif()

# KAMITE_LTO: also /GL for ps2_iop and the port sources (linked with /LTCG). ps2_runtime always gets /GL in
# RelWithDebInfo/Release from the runtime's own EnableFastReleaseMode, and GHR.exe links /LTCG in RelWithDebInfo
# (src/CMakeLists.txt). The generated code (~10k files) never gets /GL.
option(KAMITE_LTO "Whole-program optimization of the runtime, the IOP and the port (not the generated code)" OFF)
if(MSVC AND KAMITE_LTO AND TARGET kamite)
    foreach(target ps2_runtime ps2_iop kamite)
        target_compile_options(${target} PRIVATE $<$<CONFIG:RelWithDebInfo,Release>:/GL>)
    endforeach()
    set_property(TARGET ps2_runtime ps2_iop APPEND PROPERTY STATIC_LIBRARY_OPTIONS $<$<CONFIG:RelWithDebInfo,Release>:/LTCG>)
    target_link_options(kamite PRIVATE $<$<CONFIG:RelWithDebInfo,Release>:/LTCG>)
endif()
# KAMITE_LINUX_LTO: the same on Linux with the portable (zig / clang) toolchain, as ThinLTO: the runtime, the IOP and the
# port sources. The generated code stays out, as on
# Windows. Float results don't change: no fast-math, and the native files' -ffp-contract=off lives in their IR.
option(KAMITE_LINUX_LTO "ThinLTO of the runtime, the IOP and the port on Linux and Android (not the generated code)" ON)
if((KAMITE_LINUX_PORTABLE OR ANDROID) AND KAMITE_LINUX_LTO AND TARGET kamite)
    set(KAMITE_THIN_LTO $<$<CONFIG:RelWithDebInfo,Release>:-flto=thin>)
    foreach(target ps2_runtime ps2_iop kamite)
        target_compile_options(${target} PRIVATE ${KAMITE_THIN_LTO})
    endforeach()
    target_link_options(kamite PRIVATE ${KAMITE_THIN_LTO})
    message(STATUS "Kamite: ThinLTO for the runtime, the IOP and the port")
endif()
