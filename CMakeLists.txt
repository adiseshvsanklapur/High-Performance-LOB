cmake_minimum_required(VERSION 3.14)
project(HighPerformanceLOB CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optimization flags for "Pro" performance
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -Wall -Wextra -pthread")

include_directories(include)

# LOB Library
add_library(lob_engine
    src/LOB.cpp
)

# Benchmark Executable
add_executable(lob_benchmark
    src/benchmark.cpp
)

# Interactive CLI
add_executable(lob_cli
    src/cli.cpp
)

target_link_libraries(lob_benchmark lob_engine)
target_link_libraries(lob_cli lob_engine)
