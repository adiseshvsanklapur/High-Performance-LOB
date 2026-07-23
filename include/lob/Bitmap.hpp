#pragma once
//
// Bitmap.hpp — two-level occupancy bitmap over the price ladder.
//
// After a sweep clears a price level you need the next-best price. Linearly
// scanning the ladder array is O(levels) and, at 65k levels, murders your tail.
// Instead we keep one bit per level ("is this level occupied?") and find the
// next occupied level with hardware bit-scan (clz/ctz).
//
// Real order flow clusters at the touch — ~70% of messages hit the top few
// levels — so a single 64-bit word usually answers "what's the next level?"
// A second-level summary bitmap (one bit per 64-level word) bounds the worst
// case when activity is sparse and far from the current word, so the scan never
// walks empty words one at a time.
//
//   Level i occupied  <=>  L1[i>>6]  bit (i&63) set
//   L1 word w nonzero <=>  L2[w>>6]  bit (w&63) set
//
#include <cstdint>
#include <cstddef>

namespace lob {

template <uint32_t NUM_LEVELS>
class OccupancyBitmap {
    static_assert((NUM_LEVELS % 64) == 0, "levels must be a multiple of 64");
    static constexpr uint32_t L1_WORDS = NUM_LEVELS / 64;
    static constexpr uint32_t L2_WORDS = (L1_WORDS + 63) / 64;
public:
    inline void set(uint32_t level) {
        const uint32_t w = level >> 6;
        l1_[w] |= (1ull << (level & 63));
        l2_[w >> 6] |= (1ull << (w & 63));
    }

    inline void clear(uint32_t level) {
        const uint32_t w = level >> 6;
        l1_[w] &= ~(1ull << (level & 63));
        if (l1_[w] == 0)                       // word emptied -> clear summary
            l2_[w >> 6] &= ~(1ull << (w & 63));
    }

    inline bool test(uint32_t level) const {
        return (l1_[level >> 6] >> (level & 63)) & 1ull;
    }

    // Lowest occupied level >= `from`, or NIL_LEVEL if none. Used for asks
    // (best ask = lowest occupied ask level) and forward sweeps.
    inline uint32_t next_up(uint32_t from) const {
        if (from >= NUM_LEVELS) return NIL_LEVEL;
        uint32_t w = from >> 6;
        uint64_t bits = l1_[w] & (~0ull << (from & 63));   // mask off below `from`
        if (bits) return (w << 6) + __builtin_ctzll(bits);
        // Consult the summary to skip empty L1 words in bulk.
        uint32_t sw = w >> 6;
        uint64_t sbits = l2_[sw] & (~0ull << ((w & 63) + 1));
        for (;;) {
            if (sbits) {
                const uint32_t nw = (sw << 6) + __builtin_ctzll(sbits);
                return (nw << 6) + __builtin_ctzll(l1_[nw]);
            }
            if (++sw >= L2_WORDS) return NIL_LEVEL;
            sbits = l2_[sw];
        }
    }

    // Highest occupied level <= `from`, or NIL_LEVEL if none. Used for bids
    // (best bid = highest occupied bid level) and reverse sweeps.
    inline uint32_t next_down(uint32_t from) const {
        if (from >= NUM_LEVELS) from = NUM_LEVELS - 1;
        uint32_t w = from >> 6;
        // keep bits at or below (from&63)
        uint64_t bits = l1_[w] & (~0ull >> (63 - (from & 63)));
        if (bits) return (w << 6) + (63 - __builtin_clzll(bits));
        uint32_t sw = w >> 6;
        uint64_t sbits = (w & 63) == 0 ? 0
                        : l2_[sw] & (~0ull >> (64 - (w & 63)));
        for (;;) {
            if (sbits) {
                const uint32_t nw = (sw << 6) + (63 - __builtin_clzll(sbits));
                return (nw << 6) + (63 - __builtin_clzll(l1_[nw]));
            }
            if (sw == 0) return NIL_LEVEL;
            --sw;
            sbits = l2_[sw];
        }
    }

    void clear_all() {
        for (auto& w : l1_) w = 0;
        for (auto& w : l2_) w = 0;
    }

    static constexpr uint32_t NIL_LEVEL = 0xFFFFFFFFu;

private:
    uint64_t l1_[L1_WORDS] = {};
    uint64_t l2_[L2_WORDS] = {};
};

} // namespace lob
