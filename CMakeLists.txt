cmake_minimum_required(VERSION 3.26)
project(OcarinaOfTimeReimagined VERSION 9.3.1 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(OOT_BUILD_ENGINE "Build full Shipwright soh.exe engine target" ON)
# Shipwright enables /GL + /LTCG on soh in Release. On this 16 GB machine a single-threaded LTCG link of soh.exe
# takes ~55 min and a parallel one can run out of memory, so iteration builds keep it off; benchmark parity
# builds (same flags as the recorded M1 reference) configure with -DOOT_ENABLE_LTCG=ON.
option(OOT_ENABLE_LTCG "Keep Shipwright's whole-program optimization (/GL + /LTCG) on soh in Release" OFF)
# Shipwright links soh with a full PDB and /OPT:ICF: ~8 min per link here. Iteration builds use a FASTLINK PDB
# (symbols stay in the .obj files) without identical-COMDAT folding: same code, link in about a minute.
option(OOT_FAST_LINK "Iteration link of soh.exe: /DEBUG:FASTLINK /OPT:NOICF" ON)

# Serialize the memory-heavy link steps; compiles stay parallel.
set_property(GLOBAL APPEND PROPERTY JOB_POOLS link_pool=1)
set(CMAKE_JOB_POOL_LINK link_pool)

if(WIN32)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(VCPKG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/.vcpkg" CACHE PATH "Shared vcpkg root" FORCE)
endif()

if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()

# Lightweight static library linked by both libultraship (perf counters) and soh (CLI/profiles)
add_library(oot_reimagined_core STATIC
    src/anim/InterpolationMath.cpp
    src/anim/InterpolationMath.h
    src/core/HardwareProfiles.cpp
    src/core/HardwareProfiles.h
    src/cli/ModTestArgs.cpp
    src/cli/ModTestArgs.h
    src/gpu/ShaderDiskCache.cpp
    src/gpu/ShaderDiskCache.h
    src/gpu/GpuTimers.cpp
    src/gpu/GpuTimers.h
    src/gpu/M4Settings.cpp
    src/gpu/M4Settings.h
    src/gpu/M4PostFx.cpp
    src/gpu/M4PostFx.h
    src/gpu/M4Gbi.h
    src/gpu/M4Emissive.cpp
    src/gpu/M4Emissive.h
    src/gpu/M4Diagnostics.h
    src/gpu/M4Lighting.cpp
    src/gpu/M4Lighting.h
    src/gpu/M4Materials.cpp
    src/gpu/M4Materials.h
    src/gpu/M4Shadows.cpp
    src/gpu/M4Shadows.h
    src/testing/PerfMetrics.cpp
    src/testing/PerfMetrics.h
)

target_include_directories(oot_reimagined_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_definitions(oot_reimagined_core PRIVATE WIN32_LEAN_AND_MEAN)
    target_compile_options(oot_reimagined_core PRIVATE /utf-8 /W4 /permissive-)
endif()

if(WIN32)
    target_link_libraries(oot_reimagined_core PUBLIC
        d3d11
        dxgi
        dxguid
        psapi
    )
endif()

enable_testing()

add_executable(oot_m0_smoke_test
    tests/test_m0_foundation.cpp
)
target_link_libraries(oot_m0_smoke_test PRIVATE oot_reimagined_core)
add_test(NAME m0_foundation_smoke COMMAND oot_m0_smoke_test)

add_executable(oot_m3_interpolation_test
    tests/test_m3_interpolation.cpp
)
target_link_libraries(oot_m3_interpolation_test PRIVATE oot_reimagined_core)
if(MSVC)
    target_compile_options(oot_m3_interpolation_test PRIVATE /utf-8 /W4 /permissive-)
endif()
add_test(NAME m3_interpolation_math COMMAND oot_m3_interpolation_test)

if(OOT_BUILD_ENGINE)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/Shipwright/CMakeLists.txt")
        message(FATAL_ERROR "external/Shipwright submodule is not initialized. Run: git submodule update --init --recursive")
    endif()

    set(_shared_fc_deps "${CMAKE_CURRENT_SOURCE_DIR}/build/relwithdebinfo/_deps")
    if(EXISTS "${_shared_fc_deps}" AND NOT "${CMAKE_BINARY_DIR}/_deps" STREQUAL "${_shared_fc_deps}")
        foreach(_fc_dep ImGui StormLib libgfxd ThreadPool prism monocypher tinycc tinyxml2 yaml-cpp dr_libs zlib)
            string(TOLOWER "${_fc_dep}" _fc_lc)
            string(TOUPPER "${_fc_dep}" _fc_uc)
            if(EXISTS "${_shared_fc_deps}/${_fc_lc}-src")
                set(FETCHCONTENT_SOURCE_DIR_${_fc_uc} "${_shared_fc_deps}/${_fc_lc}-src" CACHE PATH "" FORCE)
            endif()
        endforeach()
    endif()

    add_subdirectory(external/Shipwright)

    # Link lightweight perf hooks into libultraship so Fast::Interpreter and Fast::GfxRenderingAPIDX11 can record metrics
    if(TARGET libultraship)
        target_link_libraries(libultraship PUBLIC oot_reimagined_core)
    endif()

    if(TARGET soh AND NOT OOT_ENABLE_LTCG)
        set_target_properties(soh PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE FALSE)
    endif()
    if(TARGET soh AND MSVC AND OOT_FAST_LINK AND NOT OOT_ENABLE_LTCG)
        # Later linker options win over Shipwright's /DEBUG and /OPT:ICF.
        target_link_options(soh PRIVATE /DEBUG:FASTLINK /OPT:NOICF)
    endif()

    # Compile full engine harness & PNG capture directly into the real soh.exe binary
    if(TARGET soh)
        target_sources(soh PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/core/ModSettings.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/game/M4SceneLights.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/core/ModSettings.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/testing/ModTestHarness.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/testing/ModTestHarness.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/testing/PngCapture.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/testing/PngCapture.h
        )
        target_include_directories(soh PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/external/Shipwright/soh
            ${CMAKE_CURRENT_SOURCE_DIR}/external/Shipwright/libultraship/include
            ${CMAKE_CURRENT_SOURCE_DIR}/external/Shipwright/libultraship/src
        )
    endif()
endif()
