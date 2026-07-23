#pragma once
//
// Arena.hpp — a slab/arena allocator with an intrusive free list.
//
// Orders are fixed-size and churn constantly (an add allocates, a cancel or a
// full fill frees). Going through malloc/free on that path buys you a lock, a
// size-class lookup, and unpredictable latency. Instead we mmap one big region
// up front and thread a free list through the slots themselves — alloc and
// release are a single load/store each, O(1), no syscalls on the hot path.
//
// We hand out 32-bit indices rather than 64-bit pointers so the Order struct
// can embed its list links in 4 bytes each (see Order.hpp). Indices also make
// the whole book trivially relocatable and serializable for the determinism
// checkpoints.
//
// Backing memory tries, in order: 2 MB huge/superpages (fewer TLB entries — one
// 2 MB page covers ~50k Orders vs 512 entries of 4 KB pages), then plain
// anonymous mmap. Which one we got is reported by page_kind() and printed in the
// benchmark's reproducibility section, because it materially affects the dTLB
// miss rate and therefore the tail.
//
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>
#include <sys/mman.h>
#if defined(__APPLE__)
#  include <mach/vm_statistics.h>   // VM_FLAGS_SUPERPAGE_SIZE_2MB
#endif

namespace lob {

inline constexpr uint32_t NIL = 0xFFFFFFFFu;

struct MappedRegion {
    void*  base = nullptr;
    size_t bytes = 0;
    const char* kind = "none";
};

// Allocate `bytes` of zeroed memory, preferring huge/superpages.
inline MappedRegion map_region(size_t bytes) {
    MappedRegion r;
    const size_t TWO_MB = 2ull * 1024 * 1024;
    const size_t rounded = (bytes + TWO_MB - 1) & ~(TWO_MB - 1);

#if defined(MAP_HUGETLB)   // Linux
    void* p = mmap(nullptr, rounded, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
    if (p != MAP_FAILED) { r.base = p; r.bytes = rounded; r.kind = "2MB hugepage (MAP_HUGETLB)"; return r; }
#endif
#if defined(__APPLE__)
    // macOS superpages: the "fd" argument carries VM flags. Length and address
    // must be 2 MB aligned. Supported on some configs (mostly x86); fails
    // cleanly on Apple Silicon, where we fall through to normal pages.
    void* ps = mmap(nullptr, rounded, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON, VM_FLAGS_SUPERPAGE_SIZE_2MB, 0);
    if (ps != MAP_FAILED) { r.base = ps; r.bytes = rounded; r.kind = "2MB superpage (macOS)"; return r; }
#endif
    // Plain anonymous pages.
    void* pn = mmap(nullptr, rounded, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON, -1, 0);
    if (pn == MAP_FAILED) throw std::bad_alloc();
#if defined(MADV_HUGEPAGE)  // ask the kernel to back it with THP if it can
    madvise(pn, rounded, MADV_HUGEPAGE);
    r.kind = "4KB pages (+THP hint)";
#else
    r.kind = "default pages";
#endif
    r.base = pn; r.bytes = rounded;
    return r;
}

inline void unmap_region(MappedRegion& r) {
    if (r.base) { munmap(r.base, r.bytes); r.base = nullptr; }
}

// Fixed-capacity arena of T. T must be trivially relocatable and at least
// 4 bytes (we borrow the first 4 bytes of a free slot for the free-list link).
template <typename T>
class Arena {
    static_assert(sizeof(T) >= sizeof(uint32_t), "T too small for free list");
public:
    explicit Arena(uint32_t capacity) : capacity_(capacity) {
        region_ = map_region(static_cast<size_t>(capacity) * sizeof(T));
        pool_ = static_cast<T*>(region_.base);
        // Thread the free list: slot i -> i+1, last -> NIL.
        for (uint32_t i = 0; i < capacity_ - 1; ++i)
            *link(i) = i + 1;
        *link(capacity_ - 1) = NIL;
        free_head_ = 0;
    }
    ~Arena() { unmap_region(region_); }

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    // O(1). Returns NIL when exhausted (caller decides policy; the book treats
    // exhaustion as a hard error rather than silently growing on the hot path).
    inline uint32_t alloc() {
        if (free_head_ == NIL) [[unlikely]] return NIL;
        const uint32_t idx = free_head_;
        free_head_ = *link(idx);
        ++live_;
        return idx;
    }

    inline void release(uint32_t idx) {
        *link(idx) = free_head_;
        free_head_ = idx;
        --live_;
    }

    inline T*       ptr(uint32_t idx)       { return &pool_[idx]; }
    inline const T* ptr(uint32_t idx) const { return &pool_[idx]; }
    inline T&       operator[](uint32_t idx)       { return pool_[idx]; }
    inline const T& operator[](uint32_t idx) const { return pool_[idx]; }

    uint32_t capacity()   const { return capacity_; }
    uint32_t live()       const { return live_; }
    const char* page_kind() const { return region_.kind; }

    // Invariant used by the fuzzer: live + free-list length == capacity.
    uint32_t free_list_length() const {
        uint32_t n = 0;
        for (uint32_t i = free_head_; i != NIL; i = *link(i)) ++n;
        return n;
    }

private:
    inline uint32_t* link(uint32_t idx) {
        return reinterpret_cast<uint32_t*>(&pool_[idx]);
    }
    inline const uint32_t* link(uint32_t idx) const {
        return reinterpret_cast<const uint32_t*>(&pool_[idx]);
    }

    MappedRegion region_;
    T* pool_ = nullptr;
    uint32_t capacity_ = 0;
    uint32_t free_head_ = NIL;
    uint32_t live_ = 0;
};

} // namespace lob
