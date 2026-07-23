#pragma once
//
// SpscRing.hpp — a wait-free single-producer/single-consumer ring buffer.
//
// A single-threaded book is the easy case. Splitting the parser (producer) from
// the matcher (consumer) is where memory ordering actually matters, and getting
// it right without a lock is the differentiating skill. Design points:
//
//   * head_ and tail_ live on separate 64-byte cache lines (alignas) so the
//     producer and consumer never invalidate each other's line — that false
//     sharing would otherwise dominate the handoff cost.
//   * The producer publishes with release, the consumer observes with acquire:
//     the classic acquire/release pair guarantees the payload write is visible
//     before the index advance that exposes it.
//   * Each side caches the other's index (cached_head_/cached_tail_) so the
//     common path reads its own line and only touches the shared line when the
//     cache says the ring might be full/empty.
//
// Capacity is a power of two; one slot is kept empty to distinguish full from
// empty without a separate count.
//
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>

namespace lob {

#if defined(__cpp_lib_hardware_interference_size)
inline constexpr size_t CACHELINE = std::hardware_destructive_interference_size;
#else
inline constexpr size_t CACHELINE = 64;
#endif

template <typename T, size_t CAP>
class SpscRing {
    static_assert((CAP & (CAP - 1)) == 0, "CAP must be a power of two");
    static constexpr size_t MASK = CAP - 1;
public:
    // Producer side. Returns false if the ring is full.
    bool try_push(const T& v) {
        const size_t h = head_.load(std::memory_order_relaxed);
        const size_t next = (h + 1) & MASK;
        if (next == cached_tail_) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (next == cached_tail_) return false;   // genuinely full
        }
        buf_[h] = v;
        head_.store(next, std::memory_order_release);
        return true;
    }

    // Consumer side. Returns false if the ring is empty.
    bool try_pop(T& out) {
        const size_t t = tail_.load(std::memory_order_relaxed);
        if (t == cached_head_) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (t == cached_head_) return false;      // genuinely empty
        }
        out = buf_[t];
        tail_.store((t + 1) & MASK, std::memory_order_release);
        return true;
    }

    bool empty() const {
        return head_.load(std::memory_order_acquire) ==
               tail_.load(std::memory_order_acquire);
    }

private:
    alignas(CACHELINE) std::atomic<size_t> head_{0};
    alignas(CACHELINE) std::atomic<size_t> tail_{0};
    // Producer-private / consumer-private caches of the opposite index.
    alignas(CACHELINE) size_t cached_tail_{0};
    alignas(CACHELINE) size_t cached_head_{0};
    alignas(CACHELINE) T buf_[CAP];
};

} // namespace lob
