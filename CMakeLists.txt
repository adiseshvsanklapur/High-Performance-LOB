cmake_minimum_required(VERSION 3.16)
project(HighPerformanceLOB CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# On Apple Silicon, a Rosetta-x86 cmake would otherwise emit x86_64 binaries that
# run emulated (slower, using the rdtscp path). uname -m is unreliable here (a
# Rosetta child reports x86_64), so probe the hardware directly via sysctl.
if(APPLE AND NOT CMAKE_OSX_ARCHITECTURES)
  execute_process(COMMAND sysctl -n hw.optional.arm64
                  OUTPUT_VARIABLE IS_ARM64 OUTPUT_STRIP_TRAILING_WHITESPACE
                  ERROR_QUIET)
  if(IS_ARM64 STREQUAL "1")
    set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "native arch" FORCE)
    message(STATUS "Apple Silicon detected: building native arm64")
  endif()
endif()

# Header-only engine lives in include/lob. Everything is templated for inlining,
# so there is no engine .cpp to compile — the apps include the headers directly.
add_library(lob INTERFACE)
target_include_directories(lob INTERFACE ${CMAKE_SOURCE_DIR}/include)

# Aggressive but portable optimization. -march=native lets the compiler use this
# host's clz/ctz/bit-scan and cache-line size; drop it for portable binaries.
add_compile_options(-O3 -Wall -Wextra)
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("-march=native" HAS_MARCH_NATIVE)
if(HAS_MARCH_NATIVE)
  add_compile_options(-march=native)
endif()

find_package(Threads REQUIRED)

function(lob_app name src)
  add_executable(${name} ${src})
  target_link_libraries(${name} PRIVATE lob Threads::Threads)
endfunction()

lob_app(lob_bench        apps/bench.cpp)
lob_app(lob_difftest     apps/difftest.cpp)
lob_app(lob_itch_replay  apps/itch_replay.cpp)
lob_app(lob_determinism  apps/determinism.cpp)
lob_app(lob_spsc         apps/spsc_demo.cpp)
lob_app(lob_cli          apps/cli.cpp)

enable_testing()
lob_app(lob_smoke tests/smoke.cpp)
add_test(NAME smoke        COMMAND lob_smoke)
add_test(NAME determinism  COMMAND lob_determinism)
add_test(NAME itch_selftest COMMAND lob_itch_replay --orders 200000)
add_test(NAME spsc         COMMAND lob_spsc)
# A short differential run as a correctness gate; the full campaign is separate.
add_test(NAME difftest_ci  COMMAND lob_difftest --ops 2000000 --stream 200000 --check-every 250)
