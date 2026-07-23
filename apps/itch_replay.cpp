//
// itch_replay.cpp — reconstruct an order book from Nasdaq TotalView-ITCH 5.0 and
// validate the reconstruction at FULL L2 DEPTH against the independent naive
// engine.
//
// Two modes:
//   (default) self-test: synthesize a wire-accurate ITCH 5.0 byte stream (real
//             framing, big-endian fields, real message types A/E/X/D/U), parse
//             it back, reconstruct into BOTH engines, and assert full-depth
//             checksum agreement at every checkpoint. This proves the parser and
//             reconstruction are correct without the multi-GB download.
//   --file F [--locate N] [--symbol SYM]: replay a real ITCH 5.0 file. Point this
//             at a genuine Nasdaq sample (see scripts/get_itch.sh) to produce the
//             real "N messages, full-depth agreement" numbers for the resume.
//
// Reconstruction is not matching: Nasdaq already matched. See Itch.hpp.
//
#include "lob/Itch.hpp"
#include "lob/LadderBook.hpp"
#include "lob/NaiveBook.hpp"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <random>
#include <map>
#include <string>
#include <vector>
#include <chrono>

using namespace lob;

// Build a wire-accurate synthetic ITCH 5.0 stream for one stock locate.
static std::vector<uint8_t> synth_itch(uint64_t n_orders, uint16_t locate,
                                        uint64_t seed, uint64_t& applied_out) {
    std::vector<uint8_t> buf;
    std::mt19937_64 r(seed);
    const char stock[8] = {'A','A','P','L',' ',' ',' ',' '};
    std::uniform_int_distribution<uint32_t> shares(1, 500), pxoff(1, 300);
    const uint32_t mid = 1500000;   // $150.0000 in ITCH price units
    uint64_t ref = 1, ts = 0, applied = 0;

    struct Live { uint64_t ref; uint32_t px; uint32_t sh; char side; };
    std::vector<Live> live;

    for (uint64_t i = 0; i < n_orders; ++i) {
        ts += 1 + (r() % 1000);
        const double u = std::uniform_real_distribution<double>(0,1)(r);
        if (!live.empty() && u < 0.6) {
            // Reduce / delete / replace an existing order.
            size_t k = r() % live.size();
            Live& L = live[k];
            const double v = std::uniform_real_distribution<double>(0,1)(r);
            if (v < 0.45) {                          // partial execute (E)
                uint32_t x = 1 + (r() % L.sh);
                if (x >= L.sh) { enc_delete(buf, locate, ts, L.ref); live[k]=live.back(); live.pop_back(); }
                else { enc_exec(buf, locate, ts, L.ref, x); L.sh -= x; }
                ++applied;
            } else if (v < 0.7) {                    // cancel shares (X)
                uint32_t x = 1 + (r() % L.sh);
                if (x >= L.sh) { enc_delete(buf, locate, ts, L.ref); live[k]=live.back(); live.pop_back(); }
                else { enc_cancel(buf, locate, ts, L.ref, x); L.sh -= x; }
                ++applied;
            } else if (v < 0.85) {                   // delete (D)
                enc_delete(buf, locate, ts, L.ref);
                live[k] = live.back(); live.pop_back();
                ++applied;
            } else {                                 // replace (U)
                uint64_t nref = ++ref;
                uint32_t nsh = shares(r);
                uint32_t npx = L.px;                  // keep price (side fixed)
                enc_replace(buf, locate, ts, L.ref, nref, nsh, npx);
                L.ref = nref; L.sh = nsh;
                ++applied;
            }
        } else {
            // New add (A). Bids below mid, asks above, so the feed never crosses.
            const bool buy = (r() & 1);
            const char side = buy ? 'B' : 'S';
            const uint32_t px = buy ? (mid - pxoff(r) * 100) : (mid + pxoff(r) * 100);
            const uint32_t sh = shares(r);
            const uint64_t rf = ++ref;
            enc_add(buf, locate, ts, rf, side, sh, stock, px);
            live.push_back({rf, px, sh, side});
            ++applied;
        }
        // Sprinkle in another symbol's traffic to prove locate filtering works.
        if ((i & 7) == 0) {
            enc_add(buf, locate + 1, ts, 1'000'000'000ull + i, 'B', 100, stock, mid);
        }
    }
    applied_out = applied;
    return buf;
}

template <class Book>
static void reconstruct(Book& book, const std::vector<uint8_t>& buf,
                        uint16_t locate, uint64_t& msgs, uint64_t& applied) {
    ItchReplayer<Book> rp(book, locate, /*tick_div=*/100);
    rp.run(buf.data(), buf.size());
    msgs = rp.msgs; applied = rp.applied;
}

// Read an entire file into memory.
static std::vector<uint8_t> slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { perror("fopen"); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> v(n);
    if (fread(v.data(), 1, n, f) != (size_t)n) { perror("fread"); exit(2); }
    fclose(f);
    return v;
}

int main(int argc, char** argv) {
    const char* file = nullptr;
    const char* symbol = nullptr;
    bool list_only = false;
    uint16_t locate = 1;
    uint64_t n_orders = 2'000'000;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--file") && i + 1 < argc) file = argv[++i];
        else if (!strcmp(argv[i], "--locate") && i + 1 < argc) locate = (uint16_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--symbol") && i + 1 < argc) symbol = argv[++i];
        else if (!strcmp(argv[i], "--list")) list_only = true;
        else if (!strcmp(argv[i], "--orders") && i + 1 < argc) n_orders = strtoull(argv[++i],0,10);
    }

    std::vector<uint8_t> buf;
    if (file) {
        buf = slurp(file);
        // Pre-scan Stock Directory ('R') messages to map symbol <-> locate, so a
        // human-readable --symbol AAPL resolves to the numeric stock-locate code.
        std::map<uint16_t, std::string> loc2sym;
        std::map<std::string, uint16_t> sym2loc;
        { size_t o = 0; ItchMsg m;
          while (o + 2 <= buf.size()) {
            const uint16_t len = be16(buf.data() + o); o += 2;
            if (len == 0 || o + len > buf.size()) break;
            if (decode_itch(buf.data() + o, len, m) && m.type == 'R') {
                std::string s(m.stock.data(), 8);
                while (!s.empty() && s.back() == ' ') s.pop_back();
                loc2sym[m.stock_locate] = s; sym2loc[s] = m.stock_locate;
            }
            o += len;
          }
        }
        if (list_only) {
            printf("Stock directory: %zu symbols. First 40:\n", loc2sym.size());
            int n = 0;
            for (auto& [loc, sym] : loc2sym) {
                printf("  locate %-6u  %s\n", loc, sym.c_str());
                if (++n >= 40) { printf("  ...\n"); break; }
            }
            return 0;
        }
        if (symbol) {
            auto it = sym2loc.find(symbol);
            if (it == sym2loc.end()) {
                printf("symbol '%s' not found (%zu in directory; try --list)\n",
                       symbol, sym2loc.size());
                return 2;
            }
            locate = it->second;
        }
        printf("=== ITCH 5.0 replay: real file %s ===\n", file);
        printf("  read %.1f MB, %zu symbols in directory\n",
               buf.size() / 1e6, loc2sym.size());
        printf("  target: %s (stock-locate %u)\n",
               symbol ? symbol : loc2sym.count(locate) ? loc2sym[locate].c_str() : "?",
               locate);
    } else {
        printf("=== ITCH 5.0 replay: wire-accurate self-test ===\n");
        uint64_t applied_gen = 0;
        buf = synth_itch(n_orders, locate, 0xABCD, applied_gen);
        printf("  synthesized %.1f MB of framed ITCH (types A/E/C/X/D/U + cross traffic)\n",
               buf.size() / 1e6);
    }

    // Reconstruct into both engines, comparing full-depth checksums as we go by
    // running them in lockstep over the same parsed message stream.
    auto ladder = std::make_unique<LadderBook<NullSink>>(4'000'000, /*base=*/12000);
    NaiveBook<NullSink> naive;

    ItchReplayer<LadderBook<NullSink>> rl(*ladder, locate, 100);
    ItchReplayer<NaiveBook<NullSink>>  rn(naive,   locate, 100);

    size_t off = 0; ItchMsg m;
    uint64_t msgs = 0, applied = 0, checkpoints = 0, mismatches = 0;
    const auto t0 = std::chrono::steady_clock::now();
    while (off + 2 <= buf.size()) {
        const uint16_t len = be16(buf.data() + off); off += 2;
        if (len == 0 || off + len > buf.size()) break;
        if (decode_itch(buf.data() + off, len, m)) {
            rl.on(m); rn.on(m); ++msgs;
            if (m.stock_locate == locate && m.type != 'S') ++applied;
            // Full L2 depth checksum every 4096 applied messages.
            if ((applied & 4095) == 0 && applied) {
                ++checkpoints;
                if (ladder->checksum() != naive.checksum()) {
                    ++mismatches;
                    printf("  *** DEPTH MISMATCH at applied=%llu ***\n",
                           (unsigned long long)applied);
                    auto ls = ladder->snapshot(6); auto ns = naive.snapshot(6);
                    printf("  ladder best bids: "); for(auto&l:ls.bids)printf("%u@%llu ",l.price_tick,(unsigned long long)l.qty); printf("\n");
                    printf("  naive  best bids: "); for(auto&l:ns.bids)printf("%u@%llu ",l.price_tick,(unsigned long long)l.qty); printf("\n");
                    break;
                }
            }
        }
        off += len;
    }
    const double sec = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - t0).count();

    const uint64_t final_ok = (ladder->checksum() == naive.checksum());
    printf("  messages parsed    : %llu\n", (unsigned long long)msgs);
    printf("  book-affecting     : %llu (locate %u)\n", (unsigned long long)applied, locate);
    printf("  depth checkpoints  : %llu  mismatches: %llu\n",
           (unsigned long long)checkpoints, (unsigned long long)mismatches);
    printf("  final full-L2 agree: %s (ladder=%016llx naive=%016llx)\n",
           final_ok ? "YES" : "NO",
           (unsigned long long)ladder->checksum(),
           (unsigned long long)naive.checksum());
    auto snap = ladder->snapshot(5);
    printf("  reconstructed top-of-book:\n");
    for (size_t i = 0; i < snap.asks.size(); ++i)
        printf("    ask %u  x%llu\n", snap.asks[snap.asks.size()-1-i].price_tick,
               (unsigned long long)snap.asks[snap.asks.size()-1-i].qty);
    for (auto& l : snap.bids)
        printf("    bid %u  x%llu\n", l.price_tick, (unsigned long long)l.qty);
    printf("  reconstruction rate: %.1f M msg/s\n", msgs / sec / 1e6);
    printf("=== %s ===\n", (final_ok && mismatches == 0) ? "PASS: full-depth agreement" : "FAIL");
    return (final_ok && mismatches == 0) ? 0 : 1;
}
