// A bounded ring of T for exactly one producer thread and one consumer thread.
// Only the producer calls try_emplace, try_push and try_push_n. Only the
// consumer calls front, pop, try_pop and try_pop_n. Indices run free as
// uint32_t and the capacity is a power of two, so slot = index & mask stays
// right across the 2^32 wrap. Each side keeps a copy of the other side's index
// and reloads the real index only when its copy says full or empty.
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
class spsc_ring {
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static constexpr size_t line = 64;
    static_assert(alignof(T) <= line);

public:
    explicit spsc_ring(uint32_t cap) : cap_(cap), mask_(cap - 1), slots_(alloc(cap)) {}

    // No thread may use the ring any more, so relaxed loads see the last values.
    ~spsc_ring() {
        uint32_t t = tail_.load(std::memory_order_relaxed);
        for (uint32_t h = head_.load(std::memory_order_relaxed); h != t; ++h)
            slots_[h & mask_].~T();
        ::operator delete(slots_, std::align_val_t(line));
    }

    spsc_ring(const spsc_ring &) = delete;
    spsc_ring &operator=(const spsc_ring &) = delete;

    uint32_t capacity() const { return cap_; }

    // Producer only.
    template <typename... A>
    bool try_emplace(A &&...a) {
        uint32_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_copy_ == cap_) {
            head_copy_ = head_.load(std::memory_order_acquire);
            if (t - head_copy_ == cap_) return false;
        }
        new (&slots_[t & mask_]) T(std::forward<A>(a)...);
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    bool try_push(const T &v) { return try_emplace(v); }
    bool try_push(T &&v) { return try_emplace(std::move(v)); }

    // Producer only: copies up to n items in, publishes them with one store.
    uint32_t try_push_n(const T *src, uint32_t n) {
        static_assert(std::is_nothrow_copy_constructible_v<T>);
        uint32_t t = tail_.load(std::memory_order_relaxed);
        if (cap_ - (t - head_copy_) < n) head_copy_ = head_.load(std::memory_order_acquire);
        n = std::min(n, cap_ - (t - head_copy_));
        for (uint32_t i = 0; i < n; ++i) new (&slots_[(t + i) & mask_]) T(src[i]);
        if (n != 0) tail_.store(t + n, std::memory_order_release);
        return n;
    }

    // Consumer only: the oldest item, or nullptr when the ring is empty.
    T *front() {
        uint32_t h = head_.load(std::memory_order_relaxed);
        if (tail_copy_ == h) {
            tail_copy_ = tail_.load(std::memory_order_acquire);
            if (tail_copy_ == h) return nullptr;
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
        if (tail_copy_ - h < n) tail_copy_ = tail_.load(std::memory_order_acquire);
        n = std::min(n, tail_copy_ - h);
        for (uint32_t i = 0; i < n; ++i) {
            T &s = slots_[(h + i) & mask_];
            dst[i] = std::move(s);
            s.~T();
        }
        if (n != 0) head_.store(h + n, std::memory_order_release);
        return n;
    }

private:
    static T *alloc(uint32_t cap) {
        if (cap == 0 || (cap & (cap - 1)) != 0 || cap > (1u << 31))
            throw std::invalid_argument("spsc_ring: capacity must be a power of two, at most 2^31");
        size_t bytes = (sizeof(T) * size_t{cap} + line - 1) / line * line;
        return static_cast<T *>(::operator new(bytes, std::align_val_t(line)));
    }

    // Read by both sides, written only by the constructor.
    alignas(line) const uint32_t cap_;
    const uint32_t mask_;
    T *const slots_;
    // Written by the producer: its index and its copy of the consumer's index.
    alignas(line) std::atomic<uint32_t> tail_{0};
    uint32_t head_copy_ = 0;
    // Written by the consumer: its index and its copy of the producer's index.
    alignas(line) std::atomic<uint32_t> head_{0};
    uint32_t tail_copy_ = 0;
};
