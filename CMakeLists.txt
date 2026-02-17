cmake_minimum_required(VERSION 3.16)
project(SIMDParser CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ─── Architecture / Compiler Flags ─────────────────────────────────────────

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" SIMD_SYSTEM_PROCESSOR)
set(SIMD_X86 FALSE)
if(SIMD_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|i[3-6]86")
    set(SIMD_X86 TRUE)
endif()

if(MSVC)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /O2 /Oi /GL /Gy")
    if(SIMD_X86)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /arch:AVX2")
    endif()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /W4")
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} /LTCG")
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3")
    if(SIMD_X86)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -march=native -mavx2 -msse4.2 -mbmi2 -mpopcnt")
    endif()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -funroll-loops -fomit-frame-pointer")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-exceptions -fno-rtti")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra")
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# ─── Include Directories ─────────────────────────────────────────────────────

include_directories(${CMAKE_SOURCE_DIR})

# ─── Benchmark Executable ────────────────────────────────────────────────────

add_executable(simd_benchmark
    benchmark.cpp
)

target_include_directories(simd_benchmark PRIVATE ${CMAKE_SOURCE_DIR})

if(MSVC)
    if(SIMD_X86)
        target_compile_options(simd_benchmark PRIVATE /arch:AVX2)
    endif()
elseif(SIMD_X86)
    target_compile_options(simd_benchmark PRIVATE -mavx2 -msse4.2)
endif()

# ─── Test Executable ─────────────────────────────────────────────────────────

add_executable(simd_tests
    test_parsers.cpp
)

target_include_directories(simd_tests PRIVATE ${CMAKE_SOURCE_DIR})

if(MSVC)
    if(SIMD_X86)
        target_compile_options(simd_tests PRIVATE /arch:AVX2)
    endif()
elseif(SIMD_X86)
    target_compile_options(simd_tests PRIVATE -mavx2 -msse4.2)
endif()

# ─── Replay Tool ─────────────────────────────────────────────────────────────

add_executable(itch_replay
    tools/itch_replay.cpp
)
target_include_directories(itch_replay PRIVATE ${CMAKE_SOURCE_DIR})
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    target_link_libraries(itch_replay PRIVATE ZLIB::ZLIB)
    target_compile_definitions(itch_replay PRIVATE SIMD_HAS_ZLIB=1)
else()
    target_compile_definitions(itch_replay PRIVATE SIMD_HAS_ZLIB=0)
endif()

if(MSVC)
    if(SIMD_X86)
        target_compile_options(itch_replay PRIVATE /arch:AVX2)
    endif()
elseif(SIMD_X86)
    target_compile_options(itch_replay PRIVATE -mavx2 -msse4.2)
endif()

add_executable(itch_research
    tools/itch_research.cpp
)
target_include_directories(itch_research PRIVATE ${CMAKE_SOURCE_DIR})
if(ZLIB_FOUND)
    target_link_libraries(itch_research PRIVATE ZLIB::ZLIB)
    target_compile_definitions(itch_research PRIVATE SIMD_HAS_ZLIB=1)
else()
    target_compile_definitions(itch_research PRIVATE SIMD_HAS_ZLIB=0)
endif()

if(MSVC)
    if(SIMD_X86)
        target_compile_options(itch_research PRIVATE /arch:AVX2)
    endif()
elseif(SIMD_X86)
    target_compile_options(itch_research PRIVATE -mavx2 -msse4.2)
endif()

add_executable(simd_user_app
    tools/simd_user_app.cpp
)
target_include_directories(simd_user_app PRIVATE ${CMAKE_SOURCE_DIR})
if(ZLIB_FOUND)
    target_link_libraries(simd_user_app PRIVATE ZLIB::ZLIB)
    target_compile_definitions(simd_user_app PRIVATE SIMD_HAS_ZLIB=1)
else()
    target_compile_definitions(simd_user_app PRIVATE SIMD_HAS_ZLIB=0)
endif()

if(MSVC)
    if(SIMD_X86)
        target_compile_options(simd_user_app PRIVATE /arch:AVX2)
    endif()
elseif(SIMD_X86)
    target_compile_options(simd_user_app PRIVATE -mavx2 -msse4.2)
endif()

add_executable(simd_gateway
    tools/simd_gateway.cpp
)
target_include_directories(simd_gateway PRIVATE ${CMAKE_SOURCE_DIR})
if(ZLIB_FOUND)
    target_link_libraries(simd_gateway PRIVATE ZLIB::ZLIB)
    target_compile_definitions(simd_gateway PRIVATE SIMD_HAS_ZLIB=1)
else()
    target_compile_definitions(simd_gateway PRIVATE SIMD_HAS_ZLIB=0)
endif()
if(MSVC)
    if(SIMD_X86)
        target_compile_options(simd_gateway PRIVATE /arch:AVX2)
    endif()
elseif(SIMD_X86)
    target_compile_options(simd_gateway PRIVATE -mavx2 -msse4.2)
endif()

# ─── Build Info ──────────────────────────────────────────────────────────────

message(STATUS "")
message(STATUS "=== SIMDParser Build Configuration ===")
message(STATUS "  Build Type:  ${CMAKE_BUILD_TYPE}")
message(STATUS "  C++ Standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "  Compiler:    ${CMAKE_CXX_COMPILER_ID}")
message(STATUS "")
message(STATUS "  Targets:")
message(STATUS "    simd_benchmark - throughput/latency tests")
message(STATUS "    simd_tests     - correctness tests")
message(STATUS "    itch_replay    - replay ITCH historical files")
message(STATUS "    itch_research  - export ITCH book features to CSV")
message(STATUS "    simd_user_app  - one-command PM/quant report generator")
message(STATUS "    simd_gateway   - live/pcap production ingestion runtime")
if(ZLIB_FOUND)
    message(STATUS "  Zlib:        found (itch_replay supports .gz directly)")
else()
    message(STATUS "  Zlib:        not found (itch_replay expects uncompressed input)")
endif()
message(STATUS "  Arch:        ${CMAKE_SYSTEM_PROCESSOR} (x86=${SIMD_X86})")
message(STATUS "")
message(STATUS "  Build commands:")
message(STATUS "    mkdir build && cd build")
message(STATUS "    cmake .. -DCMAKE_BUILD_TYPE=Release")
message(STATUS "    cmake --build . --config Release")
message(STATUS "")
