// A bounded ring of T for many producer threads and one consumer thread, in
// the shape of D. Vyukov's bounded queue: every slot carries a sequence
// number. seq == i means the slot is free for index i, seq == i + 1 means
// it holds the item of index i. A producer reserves index i with a CAS
// (try_push) or a fetch_add (push) on reserve_, constructs the item, then
// stores seq = i + 1. The consumer takes the item of index i when it sees
// seq == i + 1, then stores seq = i + cap, which frees the slot for index
// i + cap. Producers never read the consumer's index. Indices run free as
// uint32_t and the capacity is a power of two, at least 2.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

template <typename T>
class mpsc_seq {
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static constexpr size_t line = 64;

    struct cell {
        explicit cell(uint32_t i) : seq(i) {}
        std::atomic<uint32_t> seq;
        alignas(T) unsigned char item[sizeof(T)];
    };
    static_assert(alignof(cell) <= line);

public:
    explicit mpsc_seq(uint32_t cap) : cap_(cap), mask_(cap - 1), cells_(alloc(cap)) {}

    // No thread may use the ring any more, so relaxed loads see the last values.
    ~mpsc_seq() {
        for (uint32_t h = head_; cells_[h & mask_].seq.load(std::memory_order_relaxed) == h + 1; ++h)
            item(h)->~T();
        ::operator delete(cells_, std::align_val_t(line));
    }

    mpsc_seq(const mpsc_seq &) = delete;
    mpsc_seq &operator=(const mpsc_seq &) = delete;

    uint32_t capacity() const { return cap_; }

    // Any producer: fails when the slot of the next index is not free yet.
    // A reserved index must be filled, so T may not throw.
    template <typename... A>
    bool try_emplace(A &&...a) {
        static_assert(std::is_nothrow_constructible_v<T, A &&...>);
        uint32_t r = reserve_.load(std::memory_order_relaxed);
        for (;;) {
            int32_t d = int32_t(cells_[r & mask_].seq.load(std::memory_order_acquire) - r);
            if (d < 0) return false;
            if (d > 0)
                r = reserve_.load(std::memory_order_relaxed);
            else if (reserve_.compare_exchange_weak(r, r + 1, std::memory_order_relaxed,
                                                    std::memory_order_relaxed))
                break;
        }
        fill(r, std::forward<A>(a)...);
        return true;
    }

    // Any producer: takes the next index at once, then waits until its slot is free.
    template <typename... A>
    void emplace(A &&...a) {
        static_assert(std::is_nothrow_constructible_v<T, A &&...>);
        uint32_t r = reserve_.fetch_add(1, std::memory_order_relaxed);
        while (cells_[r & mask_].seq.load(std::memory_order_acquire) != r) cpu_relax();
        fill(r, std::forward<A>(a)...);
    }

    bool try_push(const T &v) { return try_emplace(v); }
    bool try_push(T &&v) { return try_emplace(std::move(v)); }
    void push(const T &v) { emplace(v); }
    void push(T &&v) { emplace(std::move(v)); }

    // Consumer only: the oldest item, or nullptr when it is not written yet.
    T *front() {
        if (cells_[head_ & mask_].seq.load(std::memory_order_acquire) != head_ + 1) return nullptr;
        return item(head_);
    }

    // Consumer only, after front() returned an item: destroys it, frees its slot.
    void pop() {
        item(head_)->~T();
        cells_[head_ & mask_].seq.store(head_ + cap_, std::memory_order_release);
        ++head_;
    }

    // Consumer only.
    bool try_pop(T &out) {
        T *p = front();
        if (p == nullptr) return false;
        out = std::move(*p);
        pop();
        return true;
    }

private:
    template <typename... A>
    void fill(uint32_t r, A &&...a) {
        cell &c = cells_[r & mask_];
        new (c.item) T(std::forward<A>(a)...);
        c.seq.store(r + 1, std::memory_order_release);
    }

    T *item(uint32_t i) { return std::launder(reinterpret_cast<T *>(cells_[i & mask_].item)); }

    static void cpu_relax() {
#if defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        asm volatile("yield");
#endif
    }

    static cell *alloc(uint32_t cap) {
        if (cap < 2 || (cap & (cap - 1)) != 0 || cap > (1u << 30))
            throw std::invalid_argument("mpsc_seq: capacity must be a power of two in [2, 2^30]");
        size_t bytes = (sizeof(cell) * size_t{cap} + line - 1) / line * line;
        cell *c = static_cast<cell *>(::operator new(bytes, std::align_val_t(line)));
        for (uint32_t i = 0; i < cap; ++i) new (&c[i]) cell(i);
        return c;
    }

    // Read by every thread, written only by the constructor.
    alignas(line) const uint32_t cap_;
    const uint32_t mask_;
    cell *const cells_;
    // Written by producers: the next index to reserve.
    alignas(line) std::atomic<uint32_t> reserve_{0};
    // Read and written only by the consumer: the next index to take.
    alignas(line) uint32_t head_ = 0;
};
