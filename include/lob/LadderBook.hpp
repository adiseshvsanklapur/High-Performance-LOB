#pragma once
//
// LadderBook.hpp — the fast price-time-priority matching engine.
//
// Design, top to bottom:
//
//   Price ladder          direct-indexed array of PriceLevel, one slot per tick.
//                         Lookup is a single indexed load: ladder[tick - base].
//                         No tree, no hash, no pointer chase. This is the single
//                         biggest win over the std::map baseline.
//
//   Windowing / rebasing  the array covers a sliding band of NUM_LEVELS ticks
//                         starting at base_tick_. When the market walks out of
//                         the band we rebase: recompute base and migrate the
//                         (few, clustered) occupied levels. Rebases are rare
//                         (a handful per session) and counted for the writeup.
//
//   Best price            two-level occupancy bitmap + hardware bit-scan, so the
//                         next-best level after a sweep is O(1) amortized rather
//                         than an O(levels) array scan.
//
//   Level queue           intrusive doubly-linked FIFO through the Order struct
//                         (arena indices). Price-time priority falls out for
//                         free; cancel is an O(1) unlink.
//
//   Order storage         slab arena, 32-bit indices, huge/superpages.
//
//   Id lookup             flat open-addressed IdMap (see IdMap.hpp).
//
// Order types: plain limit, IOC, FOK, post-only, iceberg, and self-trade
// prevention are all handled on the add path.
//
#include "Types.hpp"
#include "Arena.hpp"
#include "Bitmap.hpp"
#include "IdMap.hpp"
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <unordered_map>

namespace lob {

struct alignas(64) PriceLevel {
    uint32_t head = NIL;
    uint32_t tail = NIL;
    uint64_t total_qty = 0;   // aggregate DISPLAYED quantity (matches L2 view)
    uint32_t count = 0;       // resting order count
};

enum class Stp : uint8_t {
    Off,             // allow self-matches (wash) — for baseline comparison only
    CancelResting,   // cancel-oldest: drop the resting maker, taker continues
    CancelIncoming,  // cancel-newest: stop the taker at the self-match
};

struct BookStats {
    uint64_t adds = 0, cancels = 0, replaces = 0;
    uint64_t trades = 0, rebases = 0;
    uint64_t rejected_post_only = 0, rejected_fok = 0, stp_events = 0;
};

template <class Sink = NullSink, uint32_t NUM_LEVELS = (1u << 16)>
class LadderBook {
public:
    static_assert((NUM_LEVELS & (NUM_LEVELS - 1)) == 0, "NUM_LEVELS power of two");

    // capacity = max simultaneously-live orders. base_tick = low edge of the
    // initial price window (rebasing moves it as needed).
    explicit LadderBook(uint32_t capacity = 4'000'000,
                        uint32_t base_tick = 0,
                        Stp stp = Stp::CancelResting,
                        Sink sink = Sink{})
        : arena_(capacity), ids_(capacity),
          base_tick_(base_tick), stp_(stp), sink_(std::move(sink)) {}

    Sink&       sink()       { return sink_; }
    const Sink& sink() const { return sink_; }
    const BookStats& stats() const { return st_; }
    const char* page_kind() const { return arena_.page_kind(); }

    // ---- Public operations --------------------------------------------------

    void add(uint64_t id, Side side, uint32_t price_tick, uint32_t qty,
             uint8_t flags = F_NONE, uint16_t owner = 0, uint32_t peak = 0) {
        ++st_.adds;
        if (qty == 0) [[unlikely]] return;
        if (ids_.find(id)) [[unlikely]] return;   // duplicate id: ignore

        // Post-only: reject rather than take liquidity.
        if (flags & F_POST_ONLY) {
            if (would_cross(side, price_tick)) { ++st_.rejected_post_only; return; }
        }
        // Fill-or-kill: only proceed if the whole quantity can trade now.
        if (flags & F_FOK) {
            if (available_against(side, price_tick, owner) < qty) {
                ++st_.rejected_fok; return;
            }
        }

        uint32_t remaining = match(id, side, price_tick, qty, owner);

        const bool no_rest = (flags & (F_IOC | F_FOK)) != 0;
        if (remaining > 0 && !no_rest) {
            rest(id, side, price_tick, remaining, flags, owner, peak);
        }
    }

    void cancel(uint64_t id) {
        ++st_.cancels;
        const int64_t s = ids_.find_slot(id);   // probe ONCE...
        if (s < 0) [[unlikely]] return;
        const uint32_t oi = ids_.val_at(static_cast<size_t>(s));
        Order& o = arena_[oi];
        unlink_and_free(oi, o);
        ids_.erase_slot(static_cast<size_t>(s)); // ...erase by slot, no re-hash
    }

    // Replace = cancel old id + add new id. Loses time priority, as on-exchange.
    void replace(uint64_t old_id, uint64_t new_id, Side side,
                 uint32_t price_tick, uint32_t qty, uint8_t flags = F_NONE,
                 uint16_t owner = 0, uint32_t peak = 0) {
        ++st_.replaces;
        cancel(old_id);
        add(new_id, side, price_tick, qty, flags, owner, peak);
    }

    // ---- "Apply exchange messages" API --------------------------------------
    // ITCH replay is not matching: Nasdaq already matched, and the feed reports
    // the results. These place/reduce/delete directly, with no crossing logic.

    // Rest an order unconditionally (feed guarantees it does not cross).
    void place(uint64_t id, Side side, uint32_t price_tick, uint32_t qty,
               uint8_t flags = F_NONE, uint16_t owner = 0, uint32_t peak = 0) {
        ++st_.adds;
        if (qty == 0 || ids_.find(id)) [[unlikely]] return;
        rest(id, side, price_tick, qty, flags, owner, peak);
    }

    // Reduce a resting order by `shares` (an execution or partial cancel);
    // removes it if fully consumed. Returns true if the order existed.
    bool reduce(uint64_t id, uint32_t shares) {
        const int64_t s = ids_.find_slot(id);
        if (s < 0) [[unlikely]] return false;
        const uint32_t oi = ids_.val_at(static_cast<size_t>(s));
        Order& o = arena_[oi];
        if (shares >= o.qty) {   // unlink_and_free handles iceberg cleanup
            unlink_and_free(oi, o); ids_.erase_slot(static_cast<size_t>(s));
            return true;
        }
        const uint32_t idx = idx_of(o.price_tick);
        PriceLevel& pl = (o.side == uint8_t(Side::Buy)) ? bids_[idx] : asks_[idx];
        const uint32_t dec = std::min(shares, o.display_qty);
        o.qty -= shares;
        o.display_qty -= dec;
        pl.total_qty -= dec;
        // Iceberg: if the displayed slice is now exhausted but reserve remains,
        // expose a fresh slice (time priority handling is a feed-level concern
        // for reconstruction, so we keep it in place here).
        if (o.display_qty == 0 && o.qty > 0 && (o.flags & F_ICEBERG)) {
            const uint32_t slice = std::min(peak_of(o.id), o.qty);
            o.display_qty = slice; pl.total_qty += slice;
        }
        return true;
    }

    // ---- Views for validation / display ------------------------------------

    // Best prices as absolute ticks; returns false if that side is empty.
    bool best_bid(uint32_t& tick) const {
        uint32_t idx = bid_occ_.next_down(NUM_LEVELS - 1);
        if (idx == BitmapT::NIL_LEVEL) return false;
        tick = base_tick_ + idx; return true;
    }
    bool best_ask(uint32_t& tick) const {
        uint32_t idx = ask_occ_.next_up(0);
        if (idx == BitmapT::NIL_LEVEL) return false;
        tick = base_tick_ + idx; return true;
    }

    L2Book snapshot(size_t max_levels = SIZE_MAX) const {
        L2Book b;
        // Bids: high -> low.
        uint32_t idx = bid_occ_.next_down(NUM_LEVELS - 1);
        while (idx != BitmapT::NIL_LEVEL && b.bids.size() < max_levels) {
            const PriceLevel& pl = bids_[idx];
            b.bids.push_back({base_tick_ + idx, pl.total_qty, pl.count});
            if (idx == 0) break;
            idx = bid_occ_.next_down(idx - 1);
        }
        // Asks: low -> high.
        idx = ask_occ_.next_up(0);
        while (idx != BitmapT::NIL_LEVEL && b.asks.size() < max_levels) {
            const PriceLevel& pl = asks_[idx];
            b.asks.push_back({base_tick_ + idx, pl.total_qty, pl.count});
            if (idx + 1 >= NUM_LEVELS) break;
            idx = ask_occ_.next_up(idx + 1);
        }
        return b;
    }

    uint64_t checksum() const { return snapshot().checksum(); }

    // ---- Invariants, for the differential fuzzer ---------------------------
    // Returns empty string if all hold, else a description of the first breach.
    std::string check_invariants() const {
        uint32_t bb, ba;
        const bool hb = best_bid(bb), ha = best_ask(ba);
        if (hb && ha && bb >= ba)
            return "crossed book: best_bid >= best_ask";

        // Sum of level displayed qty must equal sum over live orders' display.
        uint64_t level_sum = 0, order_sum = 0, level_orders = 0, live_orders = 0;
        auto walk = [&](const PriceLevel* ladder, const BitmapT& occ, bool down) {
            uint32_t idx = down ? occ.next_down(NUM_LEVELS - 1) : occ.next_up(0);
            while (idx != BitmapT::NIL_LEVEL) {
                const PriceLevel& pl = ladder[idx];
                level_sum += pl.total_qty;
                level_orders += pl.count;
                uint32_t chain = 0; uint64_t disp = 0;
                for (uint32_t oi = pl.head; oi != NIL; oi = arena_[oi].next) {
                    ++chain; disp += arena_[oi].display_qty; ++live_orders;
                    order_sum += arena_[oi].display_qty;
                }
                if (chain != pl.count) return false;
                if (disp != pl.total_qty) return false;
                if (down) { if (idx == 0) break; idx = occ.next_down(idx - 1); }
                else { if (idx + 1 >= NUM_LEVELS) break; idx = occ.next_up(idx + 1); }
            }
            return true;
        };
        if (!walk(bids_, bid_occ_, true))  return "bid level count/qty mismatch";
        if (!walk(asks_, ask_occ_, false)) return "ask level count/qty mismatch";
        if (level_sum != order_sum)        return "level displayed qty != order displayed qty";
        if (level_orders != live_orders)   return "level order count != chained";
        if (ids_.size() != live_orders)    return "id map size != live orders";
        if (arena_.live() != live_orders)  return "arena live != live orders";
        return {};
    }

private:
    using BitmapT = OccupancyBitmap<NUM_LEVELS>;

    // ---- Windowing ----------------------------------------------------------
    inline bool in_window(uint32_t tick) const {
        return (tick - base_tick_) < NUM_LEVELS;   // unsigned wrap handles below
    }
    inline uint32_t idx_of(uint32_t tick) const { return tick - base_tick_; }

    // Bring `tick` into the window, migrating occupied levels if needed.
    void ensure_window(uint32_t tick) {
        if (in_window(tick)) [[likely]] return;
        rebase_for(tick);
    }

    void rebase_for(uint32_t tick) {
        ++st_.rebases;
        // Gather current occupancy extent (abs ticks).
        uint32_t lo = tick, hi = tick;
        uint32_t bidx = bid_occ_.next_up(0);
        while (bidx != BitmapT::NIL_LEVEL) {
            lo = std::min(lo, base_tick_ + bidx);
            hi = std::max(hi, base_tick_ + bidx);
            if (bidx + 1 >= NUM_LEVELS) break;
            bidx = bid_occ_.next_up(bidx + 1);
        }
        uint32_t aidx = ask_occ_.next_up(0);
        while (aidx != BitmapT::NIL_LEVEL) {
            lo = std::min(lo, base_tick_ + aidx);
            hi = std::max(hi, base_tick_ + aidx);
            if (aidx + 1 >= NUM_LEVELS) break;
            aidx = ask_occ_.next_up(aidx + 1);
        }
        if (hi - lo >= NUM_LEVELS)
            throw std::runtime_error("price band exceeds ladder width; grow NUM_LEVELS");

        // Center the occupied span in the new window.
        const uint32_t span = hi - lo;
        const uint32_t slack = (NUM_LEVELS - span) / 2;
        const uint32_t new_base = lo - std::min(lo, slack);

        // Snapshot occupied levels, then rebuild against the new base.
        struct Moved { uint32_t tick; PriceLevel pl; bool bid; };
        std::vector<Moved> moved;
        auto collect = [&](PriceLevel* ladder, BitmapT& occ, bool bid) {
            uint32_t i = occ.next_up(0);
            while (i != BitmapT::NIL_LEVEL) {
                moved.push_back({base_tick_ + i, ladder[i], bid});
                if (i + 1 >= NUM_LEVELS) break;
                i = occ.next_up(i + 1);
            }
        };
        collect(bids_, bid_occ_, true);
        collect(asks_, ask_occ_, false);

        // Reset the OLD slots first: after the window shifts, index i denotes a
        // different absolute tick, so any vacated slot must read back as a clean
        // empty level (head=tail=NIL, count=0). Skipping this leaves stale list
        // links that a later rest() would append onto -> corruption. Reset
        // before writing new positions so a moved level landing on a just-reset
        // slot survives.
        for (auto& m : moved) {
            const uint32_t oi = m.tick - base_tick_;
            if (m.bid) bids_[oi] = PriceLevel{}; else asks_[oi] = PriceLevel{};
        }
        bid_occ_.clear_all(); ask_occ_.clear_all();
        for (auto& m : moved) {
            const uint32_t ni = m.tick - new_base;
            if (m.bid) { bids_[ni] = m.pl; bid_occ_.set(ni); }
            else       { asks_[ni] = m.pl; ask_occ_.set(ni); }
        }
        base_tick_ = new_base;
    }

    // ---- Intrusive FIFO helpers --------------------------------------------
    inline void push_back(PriceLevel& pl, uint32_t oi) {
        Order& o = arena_[oi];
        o.next = NIL; o.prev = pl.tail;
        if (pl.tail != NIL) arena_[pl.tail].next = oi; else pl.head = oi;
        pl.tail = oi;
        ++pl.count;
    }
    inline void unlink(PriceLevel& pl, uint32_t oi) {
        Order& o = arena_[oi];
        if (o.prev != NIL) arena_[o.prev].next = o.next; else pl.head = o.next;
        if (o.next != NIL) arena_[o.next].prev = o.prev; else pl.tail = o.prev;
        --pl.count;
    }

    // Remove a resting order from its level (used by cancel).
    void unlink_and_free(uint32_t oi, Order& o) {
        if (o.flags & F_ICEBERG) [[unlikely]] ice_peak_.erase(o.id);
        const uint32_t idx = idx_of(o.price_tick);
        if (o.side == uint8_t(Side::Buy)) {
            PriceLevel& pl = bids_[idx];
            pl.total_qty -= o.display_qty;
            unlink(pl, oi);
            if (pl.head == NIL) bid_occ_.clear(idx);
        } else {
            PriceLevel& pl = asks_[idx];
            pl.total_qty -= o.display_qty;
            unlink(pl, oi);
            if (pl.head == NIL) ask_occ_.clear(idx);
        }
        arena_.release(oi);
    }

    // ---- Pre-trade checks ---------------------------------------------------
    bool would_cross(Side side, uint32_t price_tick) const {
        if (side == Side::Buy) {
            uint32_t bi = ask_occ_.next_up(0);
            return bi != BitmapT::NIL_LEVEL && (base_tick_ + bi) <= price_tick;
        } else {
            uint32_t bi = bid_occ_.next_down(NUM_LEVELS - 1);
            return bi != BitmapT::NIL_LEVEL && (base_tick_ + bi) >= price_tick;
        }
    }

    // Total marketable quantity a taker could obtain right now (for FOK).
    // Uses total order qty (hidden included) and honours STP removals.
    uint64_t available_against(Side side, uint32_t price_tick, uint16_t owner) const {
        uint64_t avail = 0;
        const bool stp_on = (stp_ != Stp::Off) && (owner != 0);
        if (side == Side::Buy) {
            uint32_t i = ask_occ_.next_up(0);
            while (i != BitmapT::NIL_LEVEL && (base_tick_ + i) <= price_tick) {
                for (uint32_t oi = asks_[i].head; oi != NIL; oi = arena_[oi].next)
                    if (!(stp_on && arena_[oi].owner == owner))
                        avail += arena_[oi].qty;
                if (i + 1 >= NUM_LEVELS) break;
                i = ask_occ_.next_up(i + 1);
            }
        } else {
            uint32_t i = bid_occ_.next_down(NUM_LEVELS - 1);
            while (i != BitmapT::NIL_LEVEL && (base_tick_ + i) >= price_tick) {
                for (uint32_t oi = bids_[i].head; oi != NIL; oi = arena_[oi].next)
                    if (!(stp_on && arena_[oi].owner == owner))
                        avail += arena_[oi].qty;
                if (i == 0) break;
                i = bid_occ_.next_down(i - 1);
            }
        }
        return avail;
    }

    // ---- The match: sweep opposite side with early exit ---------------------
    // Returns the taker's unfilled remainder.
    uint32_t match(uint64_t taker_id, Side side, uint32_t price_tick,
                   uint32_t qty, uint16_t owner) {
        if (side == Side::Buy)
            return sweep<true>(taker_id, price_tick, qty, owner);
        else
            return sweep<false>(taker_id, price_tick, qty, owner);
    }

    template <bool BuySide>
    uint32_t sweep(uint64_t taker_id, uint32_t price_tick, uint32_t qty,
                   uint16_t owner) {
        PriceLevel* opp = BuySide ? asks_ : bids_;
        BitmapT&    occ = BuySide ? ask_occ_ : bid_occ_;

        uint32_t lvl = BuySide ? occ.next_up(0) : occ.next_down(NUM_LEVELS - 1);
        while (qty > 0 && lvl != BitmapT::NIL_LEVEL) {
            const uint32_t lvl_tick = base_tick_ + lvl;
            const bool crosses = BuySide ? (lvl_tick <= price_tick)
                                         : (lvl_tick >= price_tick);
            if (!crosses) break;                       // early exit: no more fills

            PriceLevel& pl = opp[lvl];
            uint32_t oi = pl.head;
            while (qty > 0 && oi != NIL) {
                Order& resting = arena_[oi];
                const uint32_t next_oi = resting.next;

                // Self-trade prevention. owner 0 is the "anonymous / no STP"
                // sentinel, so it never self-matches.
                if (stp_ != Stp::Off && owner != 0 && resting.owner == owner) [[unlikely]] {
                    ++st_.stp_events;
                    if (stp_ == Stp::CancelIncoming) {
                        // Cancel-newest: taker gives up its remainder here.
                        return 0;
                    }
                    // Cancel-oldest: drop the resting order, no trade.
                    if (resting.flags & F_ICEBERG) ice_peak_.erase(resting.id);
                    pl.total_qty -= resting.display_qty;
                    unlink(pl, oi);
                    ids_.erase(resting.id);
                    arena_.release(oi);
                    oi = next_oi;
                    continue;
                }

                const uint32_t fill = std::min(qty, resting.qty);
                qty -= fill;
                resting.qty -= fill;

                // Displayed-volume accounting (iceberg aware).
                const uint32_t dec = std::min(fill, resting.display_qty);
                resting.display_qty -= dec;
                pl.total_qty -= dec;

                sink_.on_trade(Trade{taker_id, resting.id, lvl_tick, fill,
                                     uint8_t(BuySide ? Side::Buy : Side::Sell)});
                ++st_.trades;

                if (resting.qty == 0) {
                    if (resting.flags & F_ICEBERG) ice_peak_.erase(resting.id);
                    unlink(pl, oi);
                    ids_.erase(resting.id);
                    arena_.release(oi);
                    oi = next_oi;
                } else if (resting.display_qty == 0) {
                    // Iceberg refresh: expose a new slice, lose time priority.
                    const uint32_t slice = std::min(peak_of(resting.id), resting.qty);
                    resting.display_qty = slice;
                    pl.total_qty += slice;
                    unlink(pl, oi);
                    push_back(pl, oi);
                    oi = pl.head;          // continue from new front of queue
                } else {
                    // Partial fill of a displayed order; it stays at the front.
                    oi = next_oi;          // (qty exhausted; loop will exit)
                }
            }

            if (pl.head == NIL) {
                occ.clear(lvl);
                pl.total_qty = 0;
            }
            lvl = BuySide ? occ.next_up(lvl + 1 >= NUM_LEVELS ? NUM_LEVELS : lvl + 1)
                          : (lvl == 0 ? BitmapT::NIL_LEVEL : occ.next_down(lvl - 1));
        }
        return qty;
    }

    // ---- Rest the unfilled remainder ---------------------------------------
    void rest(uint64_t id, Side side, uint32_t price_tick, uint32_t qty,
              uint8_t flags, uint16_t owner, uint32_t peak) {
        ensure_window(price_tick);
        const uint32_t oi = arena_.alloc();
        if (oi == NIL) [[unlikely]]
            throw std::runtime_error("arena exhausted; grow capacity");

        Order& o = arena_[oi];
        o.id = id; o.qty = qty; o.price_tick = price_tick;
        o.owner = owner; o.side = uint8_t(side); o.flags = flags;
        if (flags & F_ICEBERG) [[unlikely]] {
            const uint32_t pk = peak ? peak : qty;
            ice_peak_[id] = pk;
            o.display_qty = std::min(pk, qty);
        } else {
            o.display_qty = qty;
        }

        const uint32_t idx = idx_of(price_tick);
        PriceLevel& pl = (side == Side::Buy) ? bids_[idx] : asks_[idx];
        const bool was_empty = (pl.head == NIL);
        push_back(pl, oi);
        pl.total_qty += o.display_qty;
        if (was_empty) {
            if (side == Side::Buy) bid_occ_.set(idx); else ask_occ_.set(idx);
        }
        ids_.insert(id, oi);
    }

    // Iceberg refresh size, off the hot Order struct (only ~3% of orders).
    inline uint32_t peak_of(uint64_t id) const {
        auto it = ice_peak_.find(id);
        return it != ice_peak_.end() ? it->second : 0;
    }

    // ---- Members ------------------------------------------------------------
    Arena<Order> arena_;
    IdMap        ids_;
    std::unordered_map<uint64_t, uint32_t> ice_peak_;
    PriceLevel   bids_[NUM_LEVELS];
    PriceLevel   asks_[NUM_LEVELS];
    BitmapT      bid_occ_;
    BitmapT      ask_occ_;
    uint32_t     base_tick_;
    Stp          stp_;
    Sink         sink_;
    BookStats    st_;
};

} // namespace lob
