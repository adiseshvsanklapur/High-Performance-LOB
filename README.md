# High-Performance Limit Order Book (LOB)

[![C++20](https://img.shields.io/badge/C++-20-blue.svg)](https://en.cppreference.com/w/cpp/20)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Performance](https://img.shields.io/badge/Latency-<200ns-green.svg)](#performance-the-proof)

> A low-latency matching engine demonstrating "Engine Room" systems engineering with O(1) performance for critical paths.

## Overview

This project implements a high-performance Limit Order Book (LOB) in C++. It surpasses standard implementations by utilizing hybrid data structures and low-level memory optimizations to achieve industry-grade throughput and sub-microsecond latency.

## Quick Start

```bash
# 1. Build the project
mkdir build && cd build
cmake -DCMAKE_BUILD_TYPE=Release ..
make

# 2. Run Benchmarks
./lob_benchmark

# 3. Start Interactive CLI
./lob_cli
```

## Project Highlights
### Architectural Rigor
- **Hybrid Data Structure**: `std::map` for Price-Time priority combined with a global `std::unordered_map` for $O(1)$ order lookup.
- **Intrusive List**: Zero-allocation FIFO queues at each price level using embedded pointers in the `Order` struct.
- **Memory Pooling**: Custom Arena Allocator (Slab Allocator) pre-allocates blocks of memory at startup to eliminate `malloc`/`free` latency on the hot path.

### Low-Level Optimizations
- **Branch Prediction**: Leveraging C++20 `[[likely]]` and `[[unlikely]]` attributes to prioritize matching logic paths.
- **Cache Locality**: Contiguous storage of order data within the memory pool to minimize CPU cache misses.
- **C++20 Standards**: Built with modern C++ features for maximum performance and safety.

## Performance (The Proof)

Benchmarks run with 2,000,000 orders (Normal Distribution) show the following performance:

| Metric | Result |
| :--- | :--- |
| **Throughput** | **6.58 Million orders/sec** |
| **Avg Latency** | **151.89 ns / order** |

## Project Structure

```
High-Performance-LOB/
├── include/
│   ├── LOB.hpp            # Engine interface and core structs
│   └── MemoryPool.hpp     # Template for Arena allocation
├── src/
│   ├── LOB.cpp            # Matching logic & Engine implementation
│   ├── cli.cpp            # Interactive manual testing tool
│   └── benchmark.cpp      # Performance testing suite
└── CMakeLists.txt         # Build configuration
```

## Key Features

### 1. The Matching Engine
Supports standard Limit orders with partial fills and resting order placement. Matching logic is optimized for $O(1)$ complexity relative to the number of orders in the book.

### 2. Interactive CLI
Manual testing interface for real-time order entry and book depth inspection.
- `ADD 1 B 100 10`: Place Buy order
- `PRINT`: View top 5 levels of Bid/Ask depth
- `CANCEL 1`: Zero-latency order cancellation

### 3. Performance Benchmarking
Automated generation of millions of orders to stress-test the engine and verify latency/throughput metrics.
