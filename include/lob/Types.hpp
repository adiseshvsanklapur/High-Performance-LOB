#pragma once
//
// Types.hpp — shared vocabulary for both engines: orders, order types, the
// command stream, trade events, and the L2 snapshot used for validation.
//
#include <cstdint>
#include <vector>
#include <string>

namespace lob {

enum class Side : uint8_t { Buy = 0, Sell = 1 };
inline Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }

// Order-type flags. A plain resting limit order has F_NONE.
enum OrderFlags : uint8_t {
    F_NONE      = 0,
    F_IOC       = 1u << 0,   // immediate-or-cancel: match now, cancel remainder
    F_FOK       = 1u << 1,   // fill-or-kill: fully fill now or reject entirely
    F_POST_ONLY = 1u << 2,   // never cross; reject if it would take liquidity
    F_ICEBERG   = 1u << 3,   // display `peak`, refill from hidden reserve
};

// The resting-order record. Packed to exactly 32 bytes: two per 64B cache line,
// list links are 4-byte arena indices rather than 8-byte pointers. The iceberg
// refresh size (`peak`) lives in a side table keyed by id, off the hot path,
// because only ~3% of orders are icebergs and it is read only on a refresh.
struct Order {
    uint64_t id;          // exchange order id
    uint32_t qty;         // total remaining (visible + hidden for icebergs)
    uint32_t price_tick;  // absolute price in ticks
    uint32_t prev;        // intrusive FIFO link (arena index; NIL = none)
    uint32_t next;        // intrusive FIFO link (arena index; NIL = none)
    uint32_t display_qty; // currently displayed remaining (== qty if not iceberg)
    uint16_t owner;       // participant id, for self-trade prevention
    uint8_t  side;        // Side
    uint8_t  flags;       // OrderFlags
};
static_assert(sizeof(Order) == 32, "Order should be exactly 32 bytes");

// ---- Command stream (input to both engines) --------------------------------
enum class Op : uint8_t { Add, Cancel, Replace };

struct Command {
    Op       op;
    uint8_t  side;        // Side (Add only)
    uint8_t  flags;       // OrderFlags (Add only)
    uint16_t owner;       // participant id (Add only)
    uint64_t id;          // order id (new id for Add/Replace, target for Cancel)
    uint64_t ref_id;      // Replace: id being replaced
    uint32_t price_tick;
    uint32_t qty;
    uint32_t peak;        // iceberg peak (Add only)
    uint64_t ts_ns;       // intended arrival time for coordinated-omission-free replay
};

// ---- Trade event (output of both engines) ----------------------------------
struct Trade {
    uint64_t taker_id;
    uint64_t maker_id;
    uint32_t price_tick;
    uint32_t qty;
    uint8_t  taker_side;  // Side of the aggressor
};

// ---- Sinks: how a caller observes trades. Templated into the engine so the
// common case (NullSink) compiles to nothing. --------------------------------
struct NullSink {
    inline void on_trade(const Trade&) {}
};

// FNV-1a over the trade stream — order-sensitive, so any divergence in fill
// sequence, price, or quantity changes the digest. Used for determinism +
// differential testing.
struct HashSink {
    uint64_t h = 1469598103934665603ull;
    uint64_t n = 0;
    inline void on_trade(const Trade& t) {
        mix(t.taker_id); mix(t.maker_id);
        mix(t.price_tick); mix(t.qty); mix(t.taker_side);
        ++n;
    }
    inline void mix(uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v & 0xff); h *= 1099511628211ull; v >>= 8;
        }
    }
};

struct VecSink {
    std::vector<Trade> trades;
    inline void on_trade(const Trade& t) { trades.push_back(t); }
};

// ---- L2 depth snapshot, for full-depth validation --------------------------
struct L2Level {
    uint32_t price_tick;
    uint64_t qty;     // aggregate DISPLAYED quantity at this level
    uint32_t count;   // resting order count
};
struct L2Book {
    std::vector<L2Level> bids;  // sorted high -> low
    std::vector<L2Level> asks;  // sorted low  -> high
    bool operator==(const L2Book& o) const {
        return equal_side(bids, o.bids) && equal_side(asks, o.asks);
    }
    static bool equal_side(const std::vector<L2Level>& a,
                           const std::vector<L2Level>& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].price_tick != b[i].price_tick ||
                a[i].qty != b[i].qty || a[i].count != b[i].count)
                return false;
        return true;
    }
    // FNV-1a digest of the entire L2 state (both sides, all levels).
    uint64_t checksum() const {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](uint64_t v) {
            for (int i = 0; i < 8; ++i) { h ^= (v & 0xff); h *= 1099511628211ull; v >>= 8; }
        };
        mix(bids.size());
        for (auto& l : bids) { mix(l.price_tick); mix(l.qty); mix(l.count); }
        mix(asks.size());
        for (auto& l : asks) { mix(l.price_tick); mix(l.qty); mix(l.count); }
        return h;
    }
};

} // namespace lob
