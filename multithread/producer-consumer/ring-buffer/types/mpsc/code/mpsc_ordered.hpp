// A bounded ring of T for many producer threads and one consumer thread, in
// the shape of DPDK's rte_ring. A producer reserves indices with a CAS on
// reserve_, constructs its items, then publishes them in the order of
// reservation: it waits until publish_ reaches its first index, then stores
// publish_ past its last one. The consumer reads up to publish_, as the
// consumer of an SPSC ring reads up to tail, and keeps a copy of publish_.
// Indices run free as uint32_t and the capacity is a power of two, so
// slot = index & mask stays right across the 2^32 wrap.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

template <typename T>
class mpsc_ordered {
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static constexpr size_t line = 64;
    static_assert(alignof(T) <= line);

public:
    explicit mpsc_ordered(uint32_t cap) : cap_(cap), mask_(cap - 1), slots_(alloc(cap)) {}

    // No thread may use the ring any more, so relaxed loads see the last values.
    ~mpsc_ordered() {
        uint32_t p = publish_.load(std::memory_order_relaxed);
        for (uint32_t h = head_.load(std::memory_order_relaxed); h != p; ++h)
            slots_[h & mask_].~T();
        ::operator delete(slots_, std::align_val_t(line));
    }

    mpsc_ordered(const mpsc_ordered &) = delete;
    mpsc_ordered &operator=(const mpsc_ordered &) = delete;

    uint32_t capacity() const { return cap_; }

    // Any producer. A reserved index must be published, so T may not throw.
    template <typename... A>
    bool try_emplace(A &&...a) {
        static_assert(std::is_nothrow_constructible_v<T, A &&...>);
        uint32_t r = reserve_.load(std::memory_order_acquire);
        do {
            if (r - head_.load(std::memory_order_acquire) == cap_) return false;
        } while (!reserve_.compare_exchange_weak(r, r + 1, std::memory_order_acq_rel,
                                                 std::memory_order_acquire));
        new (&slots_[r & mask_]) T(std::forward<A>(a)...);
        publish(r, 1);
        return true;
    }

    bool try_push(const T &v) { return try_emplace(v); }
    bool try_push(T &&v) { return try_emplace(std::move(v)); }

    // Any producer: reserves up to n indices with one CAS, publishes them
    // with one store.
    uint32_t try_push_n(const T *src, uint32_t n) {
        static_assert(std::is_nothrow_copy_constructible_v<T>);
        uint32_t r = reserve_.load(std::memory_order_acquire);
        uint32_t k;
        do {
            k = std::min(n, cap_ - (r - head_.load(std::memory_order_acquire)));
            if (k == 0) return 0;
        } while (!reserve_.compare_exchange_weak(r, r + k, std::memory_order_acq_rel,
                                                 std::memory_order_acquire));
        for (uint32_t i = 0; i < k; ++i) new (&slots_[(r + i) & mask_]) T(src[i]);
        publish(r, k);
        return k;
    }

    // Consumer only: the oldest item, or nullptr when nothing is published.
    T *front() {
        uint32_t h = head_.load(std::memory_order_relaxed);
        if (publish_copy_ == h) {
            publish_copy_ = publish_.load(std::memory_order_acquire);
            if (publish_copy_ == h) return nullptr;
        }
        return &slots_[h & mask_];
    }

    // Consumer only, after front() returned an item: destroys it, frees its slot.
    void pop() {
        uint32_t h = head_.load(std::memory_order_relaxed);
        slots_[h & mask_].~T();
        head_.store(h + 1, std::memory_order_release);
    }

    // Consumer only.
    bool try_pop(T &out) {
        T *p = front();
        if (p == nullptr) return false;
        out = std::move(*p);
        pop();
        return true;
    }

    // Consumer only: moves up to n items out, frees their slots with one store.
    uint32_t try_pop_n(T *dst, uint32_t n) {
        static_assert(std::is_nothrow_move_assignable_v<T>);
        uint32_t h = head_.load(std::memory_order_relaxed);
        if (publish_copy_ - h < n) publish_copy_ = publish_.load(std::memory_order_acquire);
        n = std::min(n, publish_copy_ - h);
        for (uint32_t i = 0; i < n; ++i) {
            T &s = slots_[(h + i) & mask_];
            dst[i] = std::move(s);
            s.~T();
        }
        if (n != 0) head_.store(h + n, std::memory_order_release);
        return n;
    }

private:
    // Waits until every index below r is published, then publishes r..r+k-1.
    void publish(uint32_t r, uint32_t k) {
        while (publish_.load(std::memory_order_acquire) != r) cpu_relax();
        publish_.store(r + k, std::memory_order_release);
    }

    static void cpu_relax() {
#if defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        asm volatile("yield");
#endif
    }

    static T *alloc(uint32_t cap) {
        if (cap == 0 || (cap & (cap - 1)) != 0 || cap > (1u << 31))
            throw std::invalid_argument("mpsc_ordered: capacity must be a power of two, at most 2^31");
        size_t bytes = (sizeof(T) * size_t{cap} + line - 1) / line * line;
        return static_cast<T *>(::operator new(bytes, std::align_val_t(line)));
    }

    // Read by every thread, written only by the constructor.
    alignas(line) const uint32_t cap_;
    const uint32_t mask_;
    T *const slots_;
    // Written by producers: the next index to reserve.
    alignas(line) std::atomic<uint32_t> reserve_{0};
    // Written by producers, in order: every index below it holds an item.
    alignas(line) std::atomic<uint32_t> publish_{0};
    // Written by the consumer: its index and its copy of publish_.
    alignas(line) std::atomic<uint32_t> head_{0};
    uint32_t publish_copy_ = 0;
};
