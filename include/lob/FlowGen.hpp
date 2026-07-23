#pragma once
//
// FlowGen.hpp — synthetic order flow with the STATISTICAL SHAPE of real equity
// markets. "2M simulated orders" is a smoke test, not validation, if the flow
// has the wrong shape. Uniform-random adds exercise the easy path and give the
// wrong cache behaviour. Real flow is:
//
//   * cancel-heavy      ~90-97% of messages are cancels/replaces, not adds.
//                       Cancel is the hard op: id lookup + unlink from mid-queue.
//   * touch-concentrated ~70% of messages hit the top few price levels, so the
//                       hot working set is a handful of cache lines, not the
//                       whole ladder.
//   * bursty            arrivals cluster (opens/closes/news). We model this with
//                       an on/off burst process over the intended-arrival clock,
//                       which is what the coordinated-omission-free replay needs.
//
// This is NOT a substitute for real ITCH validation (see Itch.hpp) — it is a
// controllable stand-in for benchmarking flow shape and for seeding the
// differential fuzzer. The generator only ever emits cancels/replaces for ids
// it knows are live, so every message is well-formed.
//
#include "Types.hpp"
#include <vector>
#include <random>
#include <deque>
#include <cstdint>

namespace lob {

struct FlowConfig {
    uint64_t num_messages   = 5'000'000;
    uint32_t mid_tick       = 100'000;   // ~$1000.00 at $0.01 ticks
    double   cancel_ratio   = 0.93;      // fraction of messages that are cancel/replace
    double   replace_frac   = 0.35;      // of the cancel/replace bucket, this frac are replaces
    double   marketable_frac= 0.12;      // of adds, this frac cross the spread (take liquidity)
    double   touch_frac     = 0.70;      // fraction of adds placed within `touch_levels` of touch
    uint32_t touch_levels   = 5;
    uint32_t book_halfwidth = 400;       // levels each side the mid random-walks within
    uint32_t max_live       = 300'000;   // resting-order ceiling
    uint32_t qty_min = 1, qty_max = 500;
    double   burst_on_prob  = 0.02;      // per-message chance to enter a burst
    double   burst_off_prob = 0.10;      // per-message chance to leave a burst
    double   base_ns_gap    = 250.0;     // mean inter-arrival ns outside bursts
    double   burst_ns_gap   = 8.0;       // mean inter-arrival ns inside bursts
    uint16_t num_participants = 64;      // for STP owner tags
    double   iceberg_frac   = 0.03;      // fraction of resting adds that are icebergs
    uint32_t drift_period   = 1024;      // mid takes a step every N messages
    double   drift_up_prob  = 0.5;       // P(step +1); >0.5 => directional drift
    uint64_t seed           = 0xC0FFEE;
};

class FlowGen {
public:
    explicit FlowGen(FlowConfig cfg)
        : cfg_(cfg), rng_(cfg.seed), mid_(cfg.mid_tick) {}

    // Materialize the full command stream (with intended arrival timestamps).
    std::vector<Command> generate() {
        std::vector<Command> out;
        out.reserve(cfg_.num_messages);
        std::uniform_real_distribution<double> U(0.0, 1.0);
        std::uniform_int_distribution<uint32_t> Q(cfg_.qty_min, cfg_.qty_max);
        std::uniform_int_distribution<uint16_t> P(1, cfg_.num_participants);
        std::normal_distribution<double> touchN(0.0, 1.5);
        std::uniform_int_distribution<uint32_t> wideU(0, cfg_.book_halfwidth);

        uint64_t next_id = 1;
        double now_ns = 0.0;
        bool bursting = false;

        for (uint64_t m = 0; m < cfg_.num_messages; ++m) {
            // Advance the intended-arrival clock (bursty on/off process).
            if (bursting) { if (U(rng_) < cfg_.burst_off_prob) bursting = false; }
            else          { if (U(rng_) < cfg_.burst_on_prob)  bursting = true; }
            std::exponential_distribution<double> gap(
                1.0 / (bursting ? cfg_.burst_ns_gap : cfg_.base_ns_gap));
            now_ns += gap(rng_);
            const uint64_t ts = static_cast<uint64_t>(now_ns);

            // Random (optionally directional) walk of the mid.
            if (cfg_.drift_period && (m % cfg_.drift_period) == 0) {
                mid_ += (U(rng_) < cfg_.drift_up_prob) ? 1 : uint32_t(-1);
            }

            const bool have_live = !live_.empty();
            const bool do_cancel = have_live &&
                (live_.size() >= cfg_.max_live || U(rng_) < cfg_.cancel_ratio);

            if (do_cancel) {
                // Pick a live order (bias toward recent = near touch, realistic).
                const size_t k = pick_live_index(U);
                const uint64_t victim = live_[k];
                if (U(rng_) < cfg_.replace_frac) {
                    // Replace: cancel victim, add a fresh id near touch.
                    const uint64_t nid = next_id++;
                    Command c{};
                    c.op = Op::Replace; c.ref_id = victim; c.id = nid;
                    Side side = (U(rng_) < 0.5) ? Side::Buy : Side::Sell;
                    c.side = uint8_t(side);
                    c.price_tick = touch_price(side, touchN, wideU, U, true);
                    c.qty = Q(rng_); c.owner = P(rng_); c.ts_ns = ts;
                    remove_live(k);
                    live_.push_back(nid);
                    out.push_back(c);
                } else {
                    Command c{};
                    c.op = Op::Cancel; c.id = victim; c.ts_ns = ts;
                    remove_live(k);
                    out.push_back(c);
                }
            } else {
                // Add.
                const uint64_t nid = next_id++;
                Command c{};
                c.op = Op::Add; c.id = nid;
                Side side = (U(rng_) < 0.5) ? Side::Buy : Side::Sell;
                c.side = uint8_t(side);
                c.owner = P(rng_);
                c.qty = Q(rng_);
                c.ts_ns = ts;

                const bool marketable = U(rng_) < cfg_.marketable_frac;
                if (marketable) {
                    // Cross the spread; small chance of IOC/FOK.
                    c.price_tick = crossing_price(side, wideU);
                    const double r = U(rng_);
                    if (r < 0.15) c.flags = F_IOC;
                    else if (r < 0.20) c.flags = F_FOK;
                    // marketable orders that partially rest are tracked as live
                    if (!(c.flags & (F_IOC | F_FOK))) live_.push_back(nid);
                } else {
                    c.price_tick = touch_price(side, touchN, wideU, U, false);
                    if (U(rng_) < cfg_.iceberg_frac) {
                        c.flags = F_ICEBERG;
                        c.peak = std::max(1u, c.qty / 8);
                    }
                    live_.push_back(nid);
                }
                out.push_back(c);
            }
        }
        return out;
    }

    uint32_t final_mid() const { return mid_; }

private:
    // Price within `touch_levels` of the current touch with prob touch_frac,
    // else spread across the book half-width.
    template <class TN, class WU, class UU>
    uint32_t touch_price(Side side, TN& touchN, WU& wideU, UU& U, bool /*replace*/) {
        int off;
        if (U(rng_) < cfg_.touch_frac) {
            off = 1 + static_cast<int>(std::abs(touchN(rng_)) *
                       (cfg_.touch_levels / 1.5));
            if (off > (int)cfg_.touch_levels) off = cfg_.touch_levels;
        } else {
            off = cfg_.touch_levels + 1 + (int)wideU(rng_);
        }
        // Bids sit below mid, asks above; keeps the book uncrossed on rest.
        return (side == Side::Buy) ? (mid_ - off) : (mid_ + off);
    }
    template <class WU>
    uint32_t crossing_price(Side side, WU& wideU) {
        const uint32_t reach = 1 + (wideU(rng_) % (cfg_.touch_levels + 2));
        return (side == Side::Buy) ? (mid_ + reach) : (mid_ - reach);
    }

    template <class UU>
    size_t pick_live_index(UU& U) {
        // 70% of cancels target the most-recent quarter of live orders (which
        // are the ones near the touch), matching real cancel locality.
        const size_t n = live_.size();
        if (n >= 4 && U(rng_) < 0.70) {
            const size_t lo = n - n / 4;      // most-recent quarter (near touch)
            std::uniform_int_distribution<size_t> d(lo, n - 1);
            return d(rng_);
        }
        std::uniform_int_distribution<size_t> d(0, n - 1);
        return d(rng_);
    }
    void remove_live(size_t k) {
        live_[k] = live_.back();
        live_.pop_back();
    }

    FlowConfig cfg_;
    std::mt19937_64 rng_;
    uint32_t mid_ = 0;                 // set on first use
    std::vector<uint64_t> live_;

public:
    // Initialize mid_ lazily via ctor body.
    void init_mid() { if (mid_ == 0) mid_ = cfg_.mid_tick; }
};

// Convenience: build a generator with mid initialized.
inline std::vector<Command> generate_flow(const FlowConfig& cfg) {
    FlowGen g(cfg);
    g.init_mid();
    return g.generate();
}

} // namespace lob
