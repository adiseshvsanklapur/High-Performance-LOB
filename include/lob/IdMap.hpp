#pragma once
//
// IdMap.hpp — flat, open-addressed order-id -> arena-index table.
//
// Cancels and replaces dominate real equity flow (90%+ of messages), and every
// one of them starts with an id lookup. std::unordered_map chains through
// separately-allocated nodes: a guaranteed cache miss per lookup, on the
// hottest path in the whole engine.
//
// This is a single contiguous array of {key,val} slots, so a lookup touches one
// cache line (not two, as a split key[]/val[] layout would). Fibonacci hashing
// (one multiply, high bits) spreads sequential ITCH ids across the table.
// Deletion is Robin-Hood backward-shift rather than tombstones, so the table
// never accumulates dead slots and probe length stays bounded under the
// unbounded add/cancel churn of the LOB workload.
//
// The API exposes find_slot / erase_slot separately so the cancel path can
// probe exactly ONCE (find, do the work, erase by slot) instead of hashing and
// probing a second time to delete.
//
#include <cstdint>
#include <vector>
#include <cstddef>

namespace lob {

class IdMap {
    static constexpr uint64_t EMPTY = 0xFFFFFFFFFFFFFFFFull;  // reserved key
    struct Slot { uint64_t key; uint32_t val; };             // 16 B (4 per line)
public:
    explicit IdMap(uint32_t capacity_hint) {
        uint64_t cap = 16;
        while (cap < static_cast<uint64_t>(capacity_hint) * 2) cap <<= 1; // <=50% LF
        mask_ = cap - 1;
        bits_ = static_cast<uint32_t>(__builtin_ctzll(cap));
        slots_.assign(cap, Slot{EMPTY, 0});
    }

    // Slot index of `id`, or -1. One probe start, usually a single line touched.
    inline int64_t find_slot(uint64_t id) const {
        size_t i = home(id);
        while (slots_[i].key != EMPTY) {
            if (slots_[i].key == id) return static_cast<int64_t>(i);
            i = (i + 1) & mask_;
        }
        return -1;
    }
    inline uint32_t val_at(size_t slot) const { return slots_[slot].val; }

    // Convenience pointer API (used off the hottest path).
    inline uint32_t* find(uint64_t id) {
        const int64_t s = find_slot(id);
        return s < 0 ? nullptr : &slots_[static_cast<size_t>(s)].val;
    }

    inline void insert(uint64_t id, uint32_t val) {
        size_t i = home(id);
        while (slots_[i].key != EMPTY) {
            if (slots_[i].key == id) { slots_[i].val = val; return; }
            i = (i + 1) & mask_;
        }
        slots_[i].key = id; slots_[i].val = val; ++size_;
    }

    // Erase the entry at a known slot (from find_slot), pulling back any entries
    // that probed past it so no lookup is ever cut short by a hole.
    inline void erase_slot(size_t i) {
        size_t j = i;
        for (;;) {
            j = (j + 1) & mask_;
            if (slots_[j].key == EMPTY) break;
            const size_t h = home(slots_[j].key);
            const bool movable =
                (i <= j) ? (h <= i || h > j)
                         : (h <= i && h > j);
            if (movable) { slots_[i] = slots_[j]; i = j; }
        }
        slots_[i].key = EMPTY; --size_;
    }

    inline bool erase(uint64_t id) {
        const int64_t s = find_slot(id);
        if (s < 0) return false;
        erase_slot(static_cast<size_t>(s));
        return true;
    }

    uint32_t size() const { return size_; }
    void clear() { for (auto& s : slots_) s.key = EMPTY; size_ = 0; }

private:
    // Fibonacci hashing: one multiply, take the high bits (which mix best).
    inline size_t home(uint64_t x) const {
        return static_cast<size_t>((x * 0x9E3779B97F4A7C15ull) >> (64 - bits_));
    }

    std::vector<Slot> slots_;
    size_t mask_ = 0;
    uint32_t bits_ = 0;
    uint32_t size_ = 0;
};

} // namespace lob
