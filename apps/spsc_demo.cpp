//
// spsc_demo.cpp — parser thread -> matcher thread over a wait-free SPSC ring.
//
// A single-threaded book is the easy case. Real systems separate feed parsing
// from matching so a slow parse can't stall the matcher and vice versa. The
// handoff must be lock-free and false-sharing-free or it becomes the bottleneck.
// This measures the end-to-end handoff: producer stamps each command with a
// timer reading, consumer stamps on dequeue, and we histogram the delta.
//
// Correctness guard: the consumer feeds every command into a LadderBook and we
// compare its final checksum against a single-threaded run of the same stream,
// so the concurrency can't silently corrupt state.
//
#include "lob/SpscRing.hpp"
#include "lob/LadderBook.hpp"
#include "lob/FlowGen.hpp"
#include "lob/Clock.hpp"
#include "lob/Histogram.hpp"
#include "lob/Platform.hpp"
#include <thread>
#include <atomic>
#include <cstdio>
#include <memory>
#include <vector>

using namespace lob;

struct Item { Command cmd; uint64_t enqueued_tick; };

template <class Book>
static inline void apply(Book& b, const Command& c) {
    switch (c.op) {
        case Op::Add: b.add(c.id, Side(c.side), c.price_tick, c.qty, c.flags, c.owner, c.peak); break;
        case Op::Cancel: b.cancel(c.id); break;
        case Op::Replace: b.replace(c.ref_id, c.id, Side(c.side), c.price_tick, c.qty, c.flags, c.owner, c.peak); break;
    }
}

static SpscRing<Item, (1u << 14)> g_ring;

int main() {
    FlowConfig fc; fc.num_messages = 2'000'000; fc.mid_tick = 100'000; fc.seed = 11;
    auto cmds = generate_flow(fc);
    const uint32_t base = fc.mid_tick - 5000;

    printf("=== SPSC parser->matcher handoff ===\n");
    printf("ring: wait-free SPSC, %u slots, cache-line-padded head/tail, acquire/release\n", 1u << 14);
    printf("messages: %llu\n\n", (unsigned long long)cmds.size());

    // -- Phase 1: handoff LATENCY. Consumer only drains + timestamps, so it
    // keeps pace with the producer and the ring stays near-empty; the enqueue->
    // dequeue delta is then the true cross-core handoff cost, not queue residency.
    {
        Histogram h(1u << 24);
        std::atomic<bool> done{false};
        std::thread cons([&] {
            pin_thread(6);
            Item it; uint64_t got = 0;
            while (true) {
                if (g_ring.try_pop(it)) {
                    const uint64_t deq = Clock::now();
                    h.record((uint64_t)(Clock::ticks_to_ns(double(deq - it.enqueued_tick)) + 0.5));
                    if (++got == cmds.size()) break;
                } else if (done.load(std::memory_order_acquire) && g_ring.empty()) break;
            }
        });
        std::thread prod([&] {
            pin_thread(4);
            for (auto& c : cmds) {
                Item it{c, 0};
                while (true) { it.enqueued_tick = Clock::now(); if (g_ring.try_push(it)) break; }
            }
            done.store(true, std::memory_order_release);
        });
        prod.join(); cons.join();
        printf("[1] handoff latency (drain-paced; ns): p50=%llu p90=%llu p99=%llu p99.99=%llu max=%llu\n",
               (unsigned long long)h.percentile(50), (unsigned long long)h.percentile(90),
               (unsigned long long)h.percentile(99), (unsigned long long)h.percentile(99.99),
               (unsigned long long)h.max());
        if (Clock::resolution_ns() > 5.0)
            printf("    (%.0f ns timer floor on this host; the mechanism cost is at/near 1 tick)\n",
                   Clock::resolution_ns());
    }

    // -- Phase 2: end-to-end THROUGHPUT + correctness. Consumer does real
    // matching; the ring must sustain the full matcher rate without being the
    // bottleneck, and final state must equal a single-threaded run.
    uint64_t ref_cksum;
    {
        auto b = std::make_unique<LadderBook<NullSink>>(3'000'000, base);
        for (auto& c : cmds) apply(*b, c);
        ref_cksum = b->checksum();
    }
    {
        std::atomic<bool> done{false};
        auto matcher_cksum = std::make_unique<uint64_t>(0);
        const uint64_t t0 = Clock::now();
        std::thread matcher([&] {
            pin_thread(6);
            auto book = std::make_unique<LadderBook<NullSink>>(3'000'000, base);
            Item it; uint64_t n = 0;
            while (true) {
                if (g_ring.try_pop(it)) { apply(*book, it.cmd); if (++n == cmds.size()) break; }
                else if (done.load(std::memory_order_acquire) && g_ring.empty()) break;
            }
            *matcher_cksum = book->checksum();
        });
        std::thread parser([&] {
            pin_thread(4);
            for (auto& c : cmds) { Item it{c, 0}; while (!g_ring.try_push(it)) {} }
            done.store(true, std::memory_order_release);
        });
        parser.join(); matcher.join();
        const uint64_t t1 = Clock::now();
        const double sec = Clock::ticks_to_ns(double(t1 - t0)) / 1e9;
        const bool ok = (*matcher_cksum == ref_cksum);
        printf("[2] end-to-end throughput: %.1f M msg/s through the ring (matcher does full matching)\n",
               cmds.size() / sec / 1e6);
        printf("    correctness: threaded checksum %s single-threaded reference : %s\n",
               ok ? "==" : "!=", ok ? "PASS" : "FAIL");
        printf("=== %s ===\n", ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    }
}
