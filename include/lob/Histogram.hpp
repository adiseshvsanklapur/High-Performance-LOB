#pragma once
//
// Histogram.hpp — a compact HDR-style latency histogram.
//
// Why not just store every sample? Two reasons. (1) A coordinated-omission-free
// replay of tens of millions of ITCH messages would need hundreds of MB just to
// hold the samples, and that allocation perturbs the very cache we are trying to
// measure. (2) We need high-percentile fidelity (p99.99) which a fixed-bucket
// linear histogram cannot give across a range that spans single-digit ns to
// millisecond stalls.
//
// HdrHistogram solves both: values are bucketed on a log2 scale (each "bucket"
// doubles the range) with a fixed number of linear sub-buckets inside each,
// giving a constant *relative* error (here ~0.4%, 8 sub-bucket bits) across the
// whole dynamic range at O(1) record cost and a few KB of memory.
//
#include <cstdint>
#include <vector>
#include <cstddef>
#include <cmath>
#include <algorithm>
#include <string>
#include <cstdio>

namespace lob {

class Histogram {
public:
    // precision_bits: sub-buckets per octave = 2^precision_bits.
    // 8 -> 256 sub-buckets -> ~1/256 ≈ 0.4% relative error.
    explicit Histogram(uint64_t max_value = (1ull << 32),
                       int precision_bits = 8)
        : sub_bits_(precision_bits),
          sub_count_(1u << precision_bits),
          sub_mask_(sub_count_ - 1) {
        // Layout: indices [0, sub_count_) hold values [0, sub_count_) linearly.
        // Above that, one "octave" of sub_count_ slots per msb position, msb
        // running from sub_bits_ up to the msb of max_value.
        int top_msb = 63 - __builtin_clzll(max_value | (sub_count_ * 2ull));
        int octaves = top_msb - sub_bits_ + 1;      // msb = sub_bits_ .. top_msb
        counts_.assign(static_cast<size_t>(sub_count_) * (octaves + 1), 0);
    }

    size_t bucket_slots() const { return counts_.size(); }

    inline void record(uint64_t value) {
        const size_t idx = index_for(value);
        ++counts_[idx];
        ++total_count_;
        if (value > max_seen_) max_seen_ = value;
        if (value < min_seen_) min_seen_ = value;
        sum_ += value;
    }

    void merge(const Histogram& o) {
        // Requires identical layout.
        for (size_t i = 0; i < counts_.size(); ++i) counts_[i] += o.counts_[i];
        total_count_ += o.total_count_;
        sum_ += o.sum_;
        max_seen_ = std::max(max_seen_, o.max_seen_);
        if (o.total_count_) min_seen_ = std::min(min_seen_, o.min_seen_);
    }

    void reset() {
        std::fill(counts_.begin(), counts_.end(), 0);
        total_count_ = 0; sum_ = 0;
        max_seen_ = 0; min_seen_ = UINT64_MAX;
    }

    uint64_t count() const { return total_count_; }
    uint64_t min()   const { return total_count_ ? min_seen_ : 0; }
    uint64_t max()   const { return max_seen_; }
    double   mean()  const {
        return total_count_ ? static_cast<double>(sum_) / total_count_ : 0.0;
    }

    // Value at the given percentile in [0,100].
    uint64_t percentile(double p) const {
        if (total_count_ == 0) return 0;
        const uint64_t rank =
            static_cast<uint64_t>(std::ceil((p / 100.0) * total_count_));
        uint64_t cum = 0;
        for (size_t i = 0; i < counts_.size(); ++i) {
            cum += counts_[i];
            if (cum >= rank) return value_at_index(i);
        }
        return max_seen_;
    }

private:
    // Value v (>= sub_count_) with highest set bit at position msb lies in
    // [2^msb, 2^(msb+1)). Drop the implicit leading bit and keep the next
    // sub_bits_ bits as the sub-bucket. shift = msb - sub_bits_ >= 0.
    inline size_t index_for(uint64_t value) const {
        if (value < sub_count_) return static_cast<size_t>(value);
        const int msb = 63 - __builtin_clzll(value);
        const int shift = msb - sub_bits_;
        const uint64_t sub = (value >> shift) & sub_mask_;
        const size_t idx = sub_count_ +
            static_cast<size_t>(msb - sub_bits_) * sub_count_ + sub;
        return idx < counts_.size() ? idx : counts_.size() - 1;
    }

    // Lower-edge value for a storage index (inverse of index_for).
    uint64_t value_at_index(size_t idx) const {
        if (idx < sub_count_) return static_cast<uint64_t>(idx);
        const size_t rel = idx - sub_count_;
        const int msb = sub_bits_ + static_cast<int>(rel / sub_count_);
        const uint64_t sub = rel % sub_count_;
        return (static_cast<uint64_t>(sub_count_) + sub) << (msb - sub_bits_);
    }

    int sub_bits_;
    uint32_t sub_count_;
    uint32_t sub_mask_;
    std::vector<uint64_t> counts_;
    uint64_t total_count_ = 0;
    uint64_t sum_ = 0;
    uint64_t max_seen_ = 0;
    uint64_t min_seen_ = UINT64_MAX;
};

// Aggregate across independent trials: report median-of-trials and spread.
struct TrialStats {
    double median = 0, mad = 0, min = 0, max = 0;  // median absolute deviation
    static TrialStats from(std::vector<double> xs) {
        TrialStats s;
        if (xs.empty()) return s;
        std::sort(xs.begin(), xs.end());
        s.min = xs.front(); s.max = xs.back();
        s.median = xs[xs.size() / 2];
        std::vector<double> dev;
        dev.reserve(xs.size());
        for (double x : xs) dev.push_back(std::fabs(x - s.median));
        std::sort(dev.begin(), dev.end());
        s.mad = dev[dev.size() / 2];
        return s;
    }
};

} // namespace lob
