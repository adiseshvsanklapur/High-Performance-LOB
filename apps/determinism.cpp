//
// determinism.cpp — bit-for-bit determinism and crash-recovery-by-replay.
//
// Real exchanges recover from a crash by replaying the input log into a fresh
// engine and expecting identical state. That only works if the engine is
// perfectly deterministic given its input. Here we:
//   1. Run a command stream, emitting a state hash (full L2 checksum + running
//      trade digest) at periodic checkpoints — this is the "log".
//   2. Re-run the same stream in a fresh process-equivalent engine and confirm
//      every checkpoint hash matches (determinism).
//   3. Simulate a crash at an arbitrary checkpoint K: build a brand-new engine,
//      replay only commands [0..K], and confirm its state hash equals the logged
//      checkpoint K (recovery).
//
#include "lob/LadderBook.hpp"
#include "lob/FlowGen.hpp"
#include <cstdio>
#include <memory>
#include <vector>

using namespace lob;

template <class Book>
static inline void apply(Book& b, const Command& c) {
    switch (c.op) {
        case Op::Add: b.add(c.id, Side(c.side), c.price_tick, c.qty, c.flags, c.owner, c.peak); break;
        case Op::Cancel: b.cancel(c.id); break;
        case Op::Replace: b.replace(c.ref_id, c.id, Side(c.side), c.price_tick, c.qty, c.flags, c.owner, c.peak); break;
    }
}

struct Checkpoint { uint64_t after_msg; uint64_t state_hash; };

static std::vector<Checkpoint> run(const std::vector<Command>& cmds,
                                   uint32_t base, uint64_t every,
                                   uint64_t& final_trade_digest) {
    auto book = std::make_unique<LadderBook<HashSink>>(3'000'000, base);
    std::vector<Checkpoint> cps;
    for (uint64_t i = 0; i < cmds.size(); ++i) {
        apply(*book, cmds[i]);
        if ((i % every) == 0)
            // State hash folds L2 checksum with the trade-stream digest.
            cps.push_back({i, book->checksum() ^ (book->sink().h * 1099511628211ull)});
    }
    final_trade_digest = book->sink().h;
    return cps;
}

int main() {
    FlowConfig fc; fc.num_messages = 1'000'000; fc.mid_tick = 100'000; fc.seed = 7;
    auto cmds = generate_flow(fc);
    const uint32_t base = fc.mid_tick - 5000;
    const uint64_t every = 25'000;

    printf("=== Determinism & crash-recovery-by-replay ===\n");
    printf("stream: %llu messages, checkpoint every %llu\n\n",
           (unsigned long long)cmds.size(), (unsigned long long)every);

    uint64_t d1 = 0, d2 = 0;
    auto run1 = run(cmds, base, every, d1);
    auto run2 = run(cmds, base, every, d2);

    // 1+2: two independent runs must agree at every checkpoint and on the digest.
    bool det = (run1.size() == run2.size()) && (d1 == d2);
    for (size_t i = 0; i < run1.size() && det; ++i)
        det = det && (run1[i].state_hash == run2[i].state_hash) &&
                     (run1[i].after_msg == run2[i].after_msg);
    printf("[1] determinism: two fresh runs match at all %zu checkpoints + final\n"
           "    trade digest %016llx : %s\n\n",
           run1.size(), (unsigned long long)d1, det ? "PASS" : "FAIL");

    // 3: crash at checkpoint K -> replay [0..K] -> state must equal logged hash.
    bool recov = true;
    for (size_t k : {run1.size()/4, run1.size()/2, (3*run1.size())/4, run1.size()-1}) {
        const uint64_t upto = run1[k].after_msg;
        auto book = std::make_unique<LadderBook<HashSink>>(3'000'000, base);
        for (uint64_t i = 0; i <= upto; ++i) apply(*book, cmds[i]);
        const uint64_t h = book->checksum() ^ (book->sink().h * 1099511628211ull);
        const bool ok = (h == run1[k].state_hash);
        recov = recov && ok;
        printf("[3] recover @ checkpoint %zu (msg %llu): replayed state %s logged  %s\n",
               k, (unsigned long long)upto, ok ? "==" : "!=", ok ? "PASS" : "FAIL");
    }

    printf("\n=== %s ===\n", (det && recov) ? "ALL DETERMINISM CHECKS PASS" : "FAIL");
    return (det && recov) ? 0 : 1;
}
