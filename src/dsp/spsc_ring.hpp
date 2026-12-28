#pragma once
// Transfers audio sample frames lock-free between single producer and single consumer threads using acquire/release atomics.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace vt {

template <typename T, size_t CapacityPow2>
class SpscRing {
    static_assert(CapacityPow2 >= 2 && (CapacityPow2 & (CapacityPow2 - 1)) == 0,
                  "CapacityPow2 must be a power of two >= 2");
    static_assert(std::is_trivially_copyable_v<T>,
                  "SpscRing element type must be trivially copyable");

public:
    static constexpr size_t kCapacity = CapacityPow2;
    static constexpr size_t kMask = CapacityPow2 - 1;

    SpscRing() noexcept = default;
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    static constexpr size_t capacity() noexcept {
        return kCapacity;
    }

    size_t available_read() const noexcept {
        const size_t w = write_idx_.load(std::memory_order_acquire);
        const size_t r = read_idx_.load(std::memory_order_acquire);
        return w - r;
    }

    size_t available_write() const noexcept {
        return kCapacity - available_read();
    }

    bool push(const T& item) noexcept {
        const size_t w = write_idx_.load(std::memory_order_relaxed);
        const size_t r = read_idx_.load(std::memory_order_acquire);
        if ((w - r) >= kCapacity) {
            return false;
        }
        buffer_[w & kMask] = item;
        write_idx_.store(w + 1, std::memory_order_release);
        return true;
    }

    bool pop(T& item) noexcept {
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        const size_t w = write_idx_.load(std::memory_order_acquire);
        if (w == r) {
            return false;
        }
        item = buffer_[r & kMask];
        read_idx_.store(r + 1, std::memory_order_release);
        return true;
    }

    size_t push_batch(const T* items, size_t count) noexcept {
        if (items == nullptr || count == 0) {
            return 0;
        }
        const size_t w = write_idx_.load(std::memory_order_relaxed);
        const size_t r = read_idx_.load(std::memory_order_acquire);
        const size_t avail = kCapacity - (w - r);
        const size_t n = std::min(count, avail);
        for (size_t i = 0; i < n; ++i) {
            buffer_[(w + i) & kMask] = items[i];
        }
        if (n > 0) {
            write_idx_.store(w + n, std::memory_order_release);
        }
        return n;
    }

    size_t pop_batch(T* items, size_t count) noexcept {
        if (items == nullptr || count == 0) {
            return 0;
        }
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        const size_t w = write_idx_.load(std::memory_order_acquire);
        const size_t avail = w - r;
        const size_t n = std::min(count, avail);
        for (size_t i = 0; i < n; ++i) {
            items[i] = buffer_[(r + i) & kMask];
        }
        if (n > 0) {
            read_idx_.store(r + n, std::memory_order_release);
        }
        return n;
    }

    bool peek(size_t offset, T& out) const noexcept {
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        const size_t w = write_idx_.load(std::memory_order_acquire);
        if (offset >= (w - r)) {
            return false;
        }
        out = buffer_[(r + offset) & kMask];
        return true;
    }

    T peek(size_t offset) const noexcept {
        T out{};
        (void)peek(offset, out);
        return out;
    }

    size_t discard(size_t count) noexcept {
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        const size_t w = write_idx_.load(std::memory_order_acquire);
        const size_t n = std::min(count, w - r);
        if (n > 0) {
            read_idx_.store(r + n, std::memory_order_release);
        }
        return n;
    }

    void clear() noexcept {
        write_idx_.store(0, std::memory_order_relaxed);
        read_idx_.store(0, std::memory_order_release);
    }

private:
    alignas(64) std::atomic<size_t> write_idx_{0};
    alignas(64) std::atomic<size_t> read_idx_{0};
    alignas(64) std::array<T, CapacityPow2> buffer_{};
};

}  // namespace vt
