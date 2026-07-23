//
// difftest.cpp — differential + property-based testing of the two engines.
//
// The claim "validated with 2M simulated orders" is worthless without ground
// truth: simulated flow only proves the code doesn't crash. Here the ground
// truth is a second, independently-structured engine (NaiveBook: red-black tree
// + linked lists + chained hash) that must agree with LadderBook bit-for-bit.
//
// After EVERY message we compare the incremental trade-stream digest (O(1)); at
// intervals we compare the full L2 checksum across ALL price levels and assert
// the ladder's structural invariants:
//     best_bid < best_ask
//     sum(level displayed qty) == sum(order displayed qty)
//     FIFO chain length == level.count
//     id-map size == arena live == chained order count
//
// Runs many randomized streams until an op- or time-budget is hit, so you can
// state "N CPU-hours, zero divergences". Any divergence prints the offending
// command and both books, then exits nonzero.
//
#include "lob/LadderBook.hpp"
#include "lob/NaiveBook.hpp"
#include "lob/FlowGen.hpp"
#include <cstdio>
#include <cstring>
#include <chrono>
#include <memory>
#include <random>
#include <string>

using namespace lob;

template <class Book>
static inline void apply(Book& b, const Command& c) {
    switch (c.op) {
        case Op::Add:
            b.add(c.id, Side(c.side), c.price_tick, c.qty, c.flags, c.owner, c.peak);
            break;
        case Op::Cancel:
            b.cancel(c.id);
            break;
        case Op::Replace:
            b.replace(c.ref_id, c.id, Side(c.side), c.price_tick, c.qty,
                      c.flags, c.owner, c.peak);
            break;
    }
}

static const char* opname(Op o) {
    switch (o) { case Op::Add: return "ADD"; case Op::Cancel: return "CANCEL";
                 case Op::Replace: return "REPLACE"; } return "?";
}

// Drive one command stream through a ladder of the given width and an
// independent naive reference, comparing after every message. Returns 0 on
// full agreement, nonzero (and prints the divergence) otherwise.
template <uint32_t NUM_LEVELS>
static int run_stream(const std::vector<Command>& cmds, uint32_t base,
                      uint32_t capacity, uint64_t streams, uint64_t check_every,
                      uint64_t& total_ops, uint64_t& full_checks) {
    auto ladder = std::make_unique<LadderBook<HashSink, NUM_LEVELS>>(
        capacity, base, Stp::CancelResting);
    NaiveBook<HashSink> naive(NaiveStp::CancelResting);

    for (uint64_t i = 0; i < cmds.size(); ++i) {
        const Command& c = cmds[i];
        apply(*ladder, c);
        apply(naive, c);
        ++total_ops;

        if (ladder->sink().h != naive.sink().h ||
            ladder->sink().n != naive.sink().n) {
            printf("\n*** TRADE-STREAM DIVERGENCE ***\n");
            printf("stream %llu msg %llu: %s id=%llu ref=%llu side=%u px=%u qty=%u flags=%u owner=%u\n",
                   (unsigned long long)streams, (unsigned long long)i, opname(c.op),
                   (unsigned long long)c.id, (unsigned long long)c.ref_id,
                   c.side, c.price_tick, c.qty, c.flags, c.owner);
            printf("ladder trades=%llu digest=%016llx\n",
                   (unsigned long long)ladder->sink().n, (unsigned long long)ladder->sink().h);
            printf("naive  trades=%llu digest=%016llx\n",
                   (unsigned long long)naive.sink().n, (unsigned long long)naive.sink().h);
            return 1;
        }

        if ((i % check_every) == 0) {
            ++full_checks;
            const uint64_t lc = ladder->checksum();
            const uint64_t nc = naive.checksum();
            if (lc != nc) {
                printf("\n*** L2 CHECKSUM DIVERGENCE ***\n");
                printf("stream %llu msg %llu after %s id=%llu\n",
                       (unsigned long long)streams, (unsigned long long)i,
                       opname(c.op), (unsigned long long)c.id);
                auto ls = ladder->snapshot(8); auto ns = naive.snapshot(8);
                printf("ladder cksum=%016llx  naive cksum=%016llx\n",
                       (unsigned long long)lc, (unsigned long long)nc);
                printf("ladder top bids: "); for (auto&l:ls.bids) printf("%u@%llu ",l.price_tick,(unsigned long long)l.qty); printf("\n");
                printf("naive  top bids: "); for (auto&l:ns.bids) printf("%u@%llu ",l.price_tick,(unsigned long long)l.qty); printf("\n");
                printf("ladder top asks: "); for (auto&l:ls.asks) printf("%u@%llu ",l.price_tick,(unsigned long long)l.qty); printf("\n");
                printf("naive  top asks: "); for (auto&l:ns.asks) printf("%u@%llu ",l.price_tick,(unsigned long long)l.qty); printf("\n");
                return 2;
            }
            std::string inv = ladder->check_invariants();
            if (!inv.empty()) {
                printf("\n*** INVARIANT VIOLATION: %s ***\n", inv.c_str());
                printf("stream %llu msg %llu\n", (unsigned long long)streams,
                       (unsigned long long)i);
                return 3;
            }
        }
    }
    if (ladder->checksum() != naive.checksum()) {
        printf("\n*** END-OF-STREAM CHECKSUM DIVERGENCE (stream %llu) ***\n",
               (unsigned long long)streams);
        return 4;
    }
    return 0;
}

int main(int argc, char** argv) {
    uint64_t ops_budget = 20'000'000;
    double   sec_budget = 0.0;          // 0 => use ops budget
    uint64_t seed0 = 1;
    uint64_t per_stream = 250'000;
    uint64_t check_every = 500;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--ops") && i + 1 < argc) ops_budget = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) sec_budget = atof(argv[++i]);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc) seed0 = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--stream") && i + 1 < argc) per_stream = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--check-every") && i + 1 < argc) check_every = strtoull(argv[++i], 0, 10);
    }

    printf("=== LOB differential + property test ===\n");
    printf("engines: LadderBook (array ladder+bitmap+arena) vs NaiveBook (map+list)\n");
    printf("budget: %s%llu, per-stream=%llu, full-check every %llu msgs\n\n",
           sec_budget > 0 ? "time-limited, target ops~" : "ops=",
           (unsigned long long)ops_budget, (unsigned long long)per_stream,
           (unsigned long long)check_every);

    const auto t_start = std::chrono::steady_clock::now();
    uint64_t total_ops = 0, streams = 0, full_checks = 0;
    std::mt19937_64 meta(seed0);

    auto time_up = [&]() {
        if (sec_budget <= 0) return total_ops >= ops_budget;
        double el = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t_start).count();
        return el >= sec_budget;
    };

    while (!time_up()) {
        ++streams;
        // Vary flow shape per stream so we cover many regimes.
        std::uniform_real_distribution<double> U(0, 1);
        FlowConfig fc;
        fc.seed = meta();
        fc.num_messages = per_stream;
        fc.mid_tick = 20'000 + (uint32_t)(meta() % 80'000);
        fc.cancel_ratio = 0.5 + 0.45 * U(meta);
        fc.marketable_frac = 0.05 + 0.30 * U(meta);
        fc.touch_frac = 0.4 + 0.55 * U(meta);
        fc.iceberg_frac = U(meta) < 0.5 ? 0.0 : 0.06;
        fc.num_participants = 1 + (uint16_t)(meta() % 128);   // drives STP collisions
        fc.book_halfwidth = 100 + (uint32_t)(meta() % 900);
        fc.drift_period = 256 + (uint32_t)(meta() % 2048);   // mean-reverting walk
        auto cmds = generate_flow(fc);
        const uint32_t base = fc.mid_tick > 5000 ? fc.mid_tick - 5000 : 0;

        int rc = run_stream<(1u<<16)>(cmds, base, fc.max_live + per_stream,
                                      streams, check_every, total_ops, full_checks);
        if (rc) return rc;

        if ((streams % 20) == 0 || time_up()) {
            double el = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - t_start).count();
            printf("[%6.1fs] streams=%llu  ops=%llu (%.1fM)  full-checks=%llu  divergences=0\n",
                   el, (unsigned long long)streams, (unsigned long long)total_ops,
                   total_ops / 1e6, (unsigned long long)full_checks);
            fflush(stdout);
        }
    }

    double el = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - t_start).count();
    printf("\n=== RESULT: ZERO DIVERGENCES ===\n");
    printf("streams=%llu  messages=%llu (%.2fM)  full-L2-checks=%llu  wall=%.1fs (%.4f CPU-hours)\n",
           (unsigned long long)streams, (unsigned long long)total_ops,
           total_ops / 1e6, (unsigned long long)full_checks, el, el / 3600.0);
    printf("Every message: trade-stream digests identical.\n");
    printf("Every %llu messages: full L2 depth + structural invariants verified.\n",
           (unsigned long long)check_every);
    return 0;
}
