// Minimal compile + behaviour smoke test for both engines.
#include "lob/LadderBook.hpp"
#include "lob/NaiveBook.hpp"
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>

using namespace lob;

// CHECK() is compiled out under NDEBUG (Release), which would make this test
// pass without checking anything. CHECK always runs.
#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "CHECK failed: %s  (%s:%d)\n", #cond, __FILE__, __LINE__); \
    std::abort(); } } while (0)

int main() {
    auto book = std::make_unique<LadderBook<VecSink>>(100000, /*base=*/9000);
    // Resting asks at 10001 (qty 5) and 10002 (qty 5).
    book->add(1, Side::Sell, 10001, 5);
    book->add(2, Side::Sell, 10002, 5);
    // Aggressive buy for 8 @ 10002 -> fills 5@10001 then 3@10002.
    book->add(3, Side::Buy, 10002, 8);
    auto& tr = book->sink().trades;
    CHECK(tr.size() == 2);
    CHECK(tr[0].price_tick == 10001 && tr[0].qty == 5);
    CHECK(tr[1].price_tick == 10002 && tr[1].qty == 3);
    uint32_t bb, ba;
    CHECK(book->best_ask(ba) && ba == 10002);   // 2 left resting at 10002
    CHECK(!book->best_bid(bb));                  // buy fully filled
    CHECK(book->check_invariants().empty());

    // Cancel path.
    book->add(4, Side::Buy, 9950, 10);
    book->cancel(4);
    CHECK(!book->best_bid(bb));
    CHECK(book->check_invariants().empty());

    printf("LadderBook smoke OK. page-backing: %s\n", book->page_kind());

    // Cross-check the naive engine agrees on a tiny stream.
    NaiveBook<VecSink> nb;
    nb.add(1, Side::Sell, 10001, 5);
    nb.add(2, Side::Sell, 10002, 5);
    nb.add(3, Side::Buy, 10002, 8);
    CHECK(nb.sink().trades.size() == 2);
    CHECK(nb.checksum() != 0);
    printf("NaiveBook smoke OK.\n");

    // ---- Rebasing: force the price window to migrate with a deliberately tiny
    // ladder (1024 ticks), and confirm the ladder still agrees with the naive
    // reference after the market walks far out of the initial band.
    {
        auto lad = std::make_unique<LadderBook<HashSink, 1024>>(100000, /*base=*/0,
                                                                Stp::CancelResting);
        NaiveBook<HashSink> ref(NaiveStp::CancelResting);
        uint64_t id = 1;
        uint32_t mid = 500;
        std::mt19937_64 r(2024);
        // Keep only a bounded rolling window of live orders near the touch, so
        // the occupied SPAN stays narrow while the ABSOLUTE price marches far
        // past the 1024-tick window and forces many rebases.
        for (int step = 0; step < 40000; ++step) {
            if ((step % 15) == 0) mid += 1;                 // drift 500 -> ~3100
            const bool buy = r() & 1;
            uint32_t px = buy ? mid - 1 - (r() % 5) : mid + 1 + (r() % 5);
            uint32_t q = 1 + (r() % 50);
            lad->add(id, buy ? Side::Buy : Side::Sell, px, q);
            ref.add(id, buy ? Side::Buy : Side::Sell, px, q);
            if (id > 40) {                                  // retire old orders
                lad->cancel(id - 40); ref.cancel(id - 40);
            }
            ++id;
            if ((step % 500) == 0) {
                CHECK(lad->checksum() == ref.checksum());
                CHECK(lad->check_invariants().empty());
            }
        }
        CHECK(lad->checksum() == ref.checksum());
        CHECK(lad->sink().h == ref.sink().h);
        CHECK(lad->stats().rebases > 0);
        printf("Rebasing OK: %llu window migrations, ladder==naive throughout.\n",
               (unsigned long long)lad->stats().rebases);
    }

    printf("ALL SMOKE TESTS PASSED\n");
    return 0;
}
