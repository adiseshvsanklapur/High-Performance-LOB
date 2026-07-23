#pragma once
//
// NaiveBook.hpp — the reference engine, and one of the benchmark baselines.
//
// This is the "textbook" order book: std::map<price, std::list<Order>> with a
// std::unordered_map<id, iterator> for cancels. It is deliberately written to be
// obviously correct and structurally as different from LadderBook as possible
// (red-black tree + linked lists + chained hash map, vs array ladder + bitmap +
// arena + flat map). Two implementations that share no data structures but must
// agree bit-for-bit is exactly what makes differential testing find real bugs.
//
// It also serves as the naive baseline in the benchmark: the number the ladder
// is measured against so "faster" has a referent.
//
#include "Types.hpp"
#include <map>
#include <list>
#include <unordered_map>
#include <functional>
#include <algorithm>
#include <string>

namespace lob {

// Shared STP policy enum lives in LadderBook.hpp; forward-declare a local mirror
// to avoid a hard dependency ordering. Callers pass the same values.
enum class NaiveStp : uint8_t { Off, CancelResting, CancelIncoming };

template <class Sink = NullSink>
class NaiveBook {
    struct Ord {
        uint64_t id;
        uint32_t qty;
        uint32_t display_qty;
        uint32_t peak;
        uint16_t owner;
        uint8_t  flags;
        uint32_t price_tick;
        uint8_t  side;
    };
    using Level = std::list<Ord>;
    using Bids  = std::map<uint32_t, Level, std::greater<uint32_t>>;  // high->low
    using Asks  = std::map<uint32_t, Level, std::less<uint32_t>>;     // low->high

public:
    explicit NaiveBook(NaiveStp stp = NaiveStp::CancelResting, Sink sink = Sink{})
        : stp_(stp), sink_(std::move(sink)) {}

    Sink&       sink()       { return sink_; }
    const Sink& sink() const { return sink_; }

    void add(uint64_t id, Side side, uint32_t price_tick, uint32_t qty,
             uint8_t flags = F_NONE, uint16_t owner = 0, uint32_t peak = 0) {
        if (qty == 0) return;
        if (loc_.count(id)) return;

        if (flags & F_POST_ONLY) {
            if (would_cross(side, price_tick)) return;
        }
        if (flags & F_FOK) {
            if (available_against(side, price_tick, owner) < qty) return;
        }

        uint32_t remaining = (side == Side::Buy)
            ? match<true>(id, price_tick, qty, owner)
            : match<false>(id, price_tick, qty, owner);

        const bool no_rest = (flags & (F_IOC | F_FOK)) != 0;
        if (remaining > 0 && !no_rest)
            rest(id, side, price_tick, remaining, flags, owner, peak);
    }

    void cancel(uint64_t id) {
        auto it = loc_.find(id);
        if (it == loc_.end()) return;
        remove_at(it->second);
        loc_.erase(it);
    }

    void replace(uint64_t old_id, uint64_t new_id, Side side,
                 uint32_t price_tick, uint32_t qty, uint8_t flags = F_NONE,
                 uint16_t owner = 0, uint32_t peak = 0) {
        cancel(old_id);
        add(new_id, side, price_tick, qty, flags, owner, peak);
    }

    // ---- "Apply exchange messages" API (ITCH replay, no matching) -----------
    void place(uint64_t id, Side side, uint32_t price_tick, uint32_t qty,
               uint8_t flags = F_NONE, uint16_t owner = 0, uint32_t peak = 0) {
        if (qty == 0 || loc_.count(id)) return;
        rest(id, side, price_tick, qty, flags, owner, peak);
    }

    bool reduce(uint64_t id, uint32_t shares) {
        auto it = loc_.find(id);
        if (it == loc_.end()) return false;
        Ord& o = *it->second.it;
        if (shares >= o.qty) { remove_at(it->second); loc_.erase(it); return true; }
        const uint32_t dec = std::min(shares, o.display_qty);
        o.qty -= shares;
        o.display_qty -= dec;
        if (o.display_qty == 0 && o.qty > 0 && o.peak)
            o.display_qty = std::min(o.peak, o.qty);
        return true;
    }

    L2Book snapshot(size_t max_levels = SIZE_MAX) const {
        L2Book b;
        for (auto& [px, lvl] : bids_) {
            if (b.bids.size() >= max_levels) break;
            b.bids.push_back(agg(px, lvl));
        }
        for (auto& [px, lvl] : asks_) {
            if (b.asks.size() >= max_levels) break;
            b.asks.push_back(agg(px, lvl));
        }
        return b;
    }
    uint64_t checksum() const { return snapshot().checksum(); }

    bool best_bid(uint32_t& t) const {
        if (bids_.empty()) return false; t = bids_.begin()->first; return true;
    }
    bool best_ask(uint32_t& t) const {
        if (asks_.empty()) return false; t = asks_.begin()->first; return true;
    }

private:
    struct Loc { bool bid; uint32_t price; typename Level::iterator it; };

    static L2Level agg(uint32_t px, const Level& lvl) {
        uint64_t q = 0; uint32_t c = 0;
        for (auto& o : lvl) { q += o.display_qty; ++c; }
        return {px, q, c};
    }

    bool would_cross(Side side, uint32_t price_tick) const {
        if (side == Side::Buy)
            return !asks_.empty() && asks_.begin()->first <= price_tick;
        else
            return !bids_.empty() && bids_.begin()->first >= price_tick;
    }

    uint64_t available_against(Side side, uint32_t price_tick, uint16_t owner) const {
        uint64_t avail = 0;
        const bool stp_on = (stp_ != NaiveStp::Off) && (owner != 0);
        if (side == Side::Buy) {
            for (auto& [px, lvl] : asks_) {
                if (px > price_tick) break;
                for (auto& o : lvl)
                    if (!(stp_on && o.owner == owner)) avail += o.qty;
            }
        } else {
            for (auto& [px, lvl] : bids_) {
                if (px < price_tick) break;
                for (auto& o : lvl)
                    if (!(stp_on && o.owner == owner)) avail += o.qty;
            }
        }
        return avail;
    }

    template <bool BuySide>
    uint32_t match(uint64_t taker_id, uint32_t price_tick, uint32_t qty,
                   uint16_t owner) {
        auto do_side = [&](auto& book) -> uint32_t {
            while (qty > 0 && !book.empty()) {
                auto lvlit = book.begin();
                const uint32_t px = lvlit->first;
                const bool crosses = BuySide ? (px <= price_tick) : (px >= price_tick);
                if (!crosses) break;
                Level& lvl = lvlit->second;
                auto oit = lvl.begin();
                const bool stp_on = (stp_ != NaiveStp::Off) && (owner != 0);
                while (qty > 0 && oit != lvl.end()) {
                    Ord& r = *oit;
                    if (stp_on && r.owner == owner) {
                        ++stp_events_;
                        if (stp_ == NaiveStp::CancelIncoming) return 0;
                        loc_.erase(r.id);
                        oit = lvl.erase(oit);
                        continue;
                    }
                    const uint32_t fill = std::min(qty, r.qty);
                    qty -= fill; r.qty -= fill;
                    r.display_qty -= std::min(fill, r.display_qty);
                    sink_.on_trade(Trade{taker_id, r.id, px, fill,
                                         uint8_t(BuySide ? Side::Buy : Side::Sell)});
                    if (r.qty == 0) {
                        loc_.erase(r.id);
                        oit = lvl.erase(oit);
                    } else if (r.display_qty == 0) {
                        r.display_qty = std::min(r.peak, r.qty);
                        Ord moved = r;
                        loc_.erase(r.id);
                        oit = lvl.erase(oit);
                        lvl.push_back(moved);
                        auto back = std::prev(lvl.end());
                        loc_[moved.id] = Loc{BuySide ? false : true, px, back};
                        oit = lvl.begin();
                    }
                    // else: displayed partial, stays; loop exits on qty==0
                }
                if (lvl.empty()) book.erase(lvlit);
            }
            return qty;
        };
        if constexpr (BuySide) return do_side(asks_);
        else                   return do_side(bids_);
    }

    void rest(uint64_t id, Side side, uint32_t price_tick, uint32_t qty,
              uint8_t flags, uint16_t owner, uint32_t peak) {
        Ord o;
        o.id = id; o.qty = qty; o.price_tick = price_tick;
        o.owner = owner; o.flags = flags; o.side = uint8_t(side);
        o.peak = (flags & F_ICEBERG) ? (peak ? peak : qty) : 0;
        o.display_qty = (flags & F_ICEBERG) ? std::min(o.peak, qty) : qty;
        if (side == Side::Buy) {
            Level& lvl = bids_[price_tick];
            lvl.push_back(o);
            loc_[id] = Loc{true, price_tick, std::prev(lvl.end())};
        } else {
            Level& lvl = asks_[price_tick];
            lvl.push_back(o);
            loc_[id] = Loc{false, price_tick, std::prev(lvl.end())};
        }
    }

    void remove_at(const Loc& l) {
        if (l.bid) {
            auto b = bids_.find(l.price);
            b->second.erase(l.it);
            if (b->second.empty()) bids_.erase(b);
        } else {
            auto a = asks_.find(l.price);
            a->second.erase(l.it);
            if (a->second.empty()) asks_.erase(a);
        }
    }

    Bids bids_;
    Asks asks_;
    std::unordered_map<uint64_t, Loc> loc_;
    NaiveStp stp_;
    Sink sink_;
    uint64_t stp_events_ = 0;
};

} // namespace lob
