cmake_minimum_required(VERSION 3.26)
project(OcarinaOfTimeReimagined VERSION 9.3.1 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(OOT_BUILD_ENGINE "Build full Shipwright soh.exe engine target" ON)
option(OOT_ENABLE_AVX2 "Enable AVX2 SIMD fast paths on x86_64 CPUs" ON)

if(WIN32)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(VCPKG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/.vcpkg" CACHE PATH "Shared vcpkg root" FORCE)
endif()

if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()

# Lightweight static library linked by both libultraship (perf counters) and soh (CLI/profiles)
add_library(oot_reimagined_core STATIC
    src/core/HardwareProfiles.cpp
    src/core/HardwareProfiles.h
    src/cli/ModTestArgs.cpp
    src/cli/ModTestArgs.h
    src/gpu/ShaderDiskCache.cpp
    src/gpu/ShaderDiskCache.h
    src/sim/SimdMath.cpp
    src/sim/SimdMath.h
    src/testing/PerfMetrics.cpp
    src/testing/PerfMetrics.h
)

target_include_directories(oot_reimagined_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_definitions(oot_reimagined_core PRIVATE WIN32_LEAN_AND_MEAN)
    target_compile_options(oot_reimagined_core PRIVATE /utf-8 /W4 /permissive-)
    if(OOT_ENABLE_AVX2)
        target_compile_options(oot_reimagined_core PRIVATE /arch:AVX2)
    endif()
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

    # Compile full engine harness & PNG capture directly into the real soh.exe binary
    if(TARGET soh)
        target_sources(soh PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/sim/SpatialHashCollision.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/sim/SpatialHashCollision.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/streaming/RoomPrefetch.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/streaming/RoomPrefetch.h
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
