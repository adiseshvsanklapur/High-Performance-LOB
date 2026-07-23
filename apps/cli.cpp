//
// cli.cpp — interactive order entry against the ladder engine. Useful for
// eyeballing behaviour and demoing order types by hand.
//
#include "lob/LadderBook.hpp"
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <memory>

using namespace lob;

static void usage() {
    printf(
      "Commands:\n"
      "  ADD <id> <B|S> <price> <qty> [IOC|FOK|POST|ICE:<peak>] [owner:<n>]\n"
      "  CANCEL <id>\n"
      "  REPLACE <old_id> <new_id> <B|S> <price> <qty>\n"
      "  PRINT [n]      show top n levels (default 5)\n"
      "  BEST           show best bid/ask + spread\n"
      "  STATS          show engine counters\n"
      "  HELP | EXIT\n");
}

int main() {
    // Heap-allocate: the ladder arrays are multi-MB.
    auto book = std::make_unique<LadderBook<VecSink>>(1'000'000, /*base=*/0);
    printf("Ladder LOB CLI. 'HELP' for commands. (prices are integer ticks)\n");

    std::string line;
    while (true) {
        printf("> "); std::fflush(stdout);
        if (!std::getline(std::cin, line)) break;
        std::stringstream ss(line);
        std::string cmd; ss >> cmd;
        for (auto& c : cmd) c = std::toupper(c);
        if (cmd.empty()) continue;

        if (cmd == "EXIT") break;
        else if (cmd == "HELP") usage();
        else if (cmd == "ADD") {
            uint64_t id; std::string s; uint32_t px, qty;
            if (!(ss >> id >> s >> px >> qty)) { printf("bad ADD\n"); continue; }
            Side side = (s=="S"||s=="s") ? Side::Sell : Side::Buy;
            uint8_t flags = F_NONE; uint32_t peak = 0; uint16_t owner = 0;
            std::string tok;
            while (ss >> tok) {
                std::string up = tok; for (auto& c : up) c = std::toupper(c);
                if (up == "IOC") flags |= F_IOC;
                else if (up == "FOK") flags |= F_FOK;
                else if (up == "POST") flags |= F_POST_ONLY;
                else if (up.rfind("ICE:",0)==0) { flags |= F_ICEBERG; peak = std::stoul(up.substr(4)); }
                else if (up.rfind("OWNER:",0)==0) owner = (uint16_t)std::stoul(up.substr(6));
            }
            const size_t before = book->sink().trades.size();
            book->add(id, side, px, qty, flags, owner, peak);
            const size_t fills = book->sink().trades.size() - before;
            printf("  ok (id %llu, %zu fills)\n", (unsigned long long)id, fills);
        }
        else if (cmd == "CANCEL") {
            uint64_t id; if (!(ss>>id)) { printf("bad CANCEL\n"); continue; }
            book->cancel(id); printf("  cancelled %llu\n", (unsigned long long)id);
        }
        else if (cmd == "REPLACE") {
            uint64_t oid, nid; std::string s; uint32_t px, qty;
            if (!(ss>>oid>>nid>>s>>px>>qty)) { printf("bad REPLACE\n"); continue; }
            Side side = (s=="S"||s=="s") ? Side::Sell : Side::Buy;
            book->replace(oid, nid, side, px, qty);
            printf("  replaced %llu -> %llu\n", (unsigned long long)oid, (unsigned long long)nid);
        }
        else if (cmd == "BEST") {
            uint32_t bb, ba; bool hb = book->best_bid(bb), ha = book->best_ask(ba);
            printf("  bid %s  ask %s  spread %s\n",
                   hb?std::to_string(bb).c_str():"-",
                   ha?std::to_string(ba).c_str():"-",
                   (hb&&ha)?std::to_string(ba-bb).c_str():"-");
        }
        else if (cmd == "PRINT") {
            size_t n = 5; ss >> n;
            auto snap = book->snapshot(n);
            printf("        ---- ASKS ----\n");
            for (size_t i = snap.asks.size(); i-- > 0;)
                printf("   %10u | %-10llu (%u)\n", snap.asks[i].price_tick,
                       (unsigned long long)snap.asks[i].qty, snap.asks[i].count);
            printf("   ------------------\n");
            for (auto& l : snap.bids)
                printf("   %10u | %-10llu (%u)\n", l.price_tick,
                       (unsigned long long)l.qty, l.count);
            printf("        ---- BIDS ----\n");
        }
        else if (cmd == "STATS") {
            auto& s = book->stats();
            printf("  adds=%llu cancels=%llu replaces=%llu trades=%llu rebases=%llu\n"
                   "  rejected(post-only)=%llu rejected(FOK)=%llu stp-events=%llu\n",
                   (unsigned long long)s.adds, (unsigned long long)s.cancels,
                   (unsigned long long)s.replaces, (unsigned long long)s.trades,
                   (unsigned long long)s.rebases, (unsigned long long)s.rejected_post_only,
                   (unsigned long long)s.rejected_fok, (unsigned long long)s.stp_events);
        }
        else printf("  unknown command. HELP for list.\n");
    }
    return 0;
}
