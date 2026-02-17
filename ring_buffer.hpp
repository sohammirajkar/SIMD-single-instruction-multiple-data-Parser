#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <type_traits>
#include <vector>

// ─── SPSC Bounded Ring Buffer ────────────────────────────────────────────────
template <typename T, size_t Capacity>
class SPSCQueue {
    static_assert(Capacity >= 2, "Capacity must be >= 2");
    static_assert(std::is_trivially_copyable<T>::value,
                  "SPSCQueue expects trivially-copyable payloads");

public:
    bool push(const T& item) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t next = (tail + 1) % Capacity;
        if (next == head_.load(std::memory_order_acquire)) {
            return false; // full
        }
        buf_[tail] = item;
        tail_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& out) {
        const size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) {
            return false; // empty
        }
        out = buf_[head];
        head_.store((head + 1) % Capacity, std::memory_order_release);
        return true;
    }

    size_t sizeApprox() const {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        if (t >= h) return t - h;
        return Capacity - h + t;
    }

private:
    std::array<T, Capacity> buf_{};
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

// ─── MPMC Bounded Queue (Vyukov) ─────────────────────────────────────────────
template <typename T, size_t Capacity>
class MPMCQueue {
    static_assert((Capacity & (Capacity - 1)) == 0,
                  "Capacity must be power of two");
    static_assert(std::is_trivially_copyable<T>::value,
                  "MPMCQueue expects trivially-copyable payloads");

public:
    MPMCQueue() {
        for (size_t i = 0; i < Capacity; i++) {
            cells_[i].seq.store(i, std::memory_order_relaxed);
        }
    }

    bool push(const T& data) {
        Cell* cell = nullptr;
        size_t pos = enqueue_pos_.load(std::memory_order_relaxed);

        for (;;) {
            cell = &cells_[pos & mask_];
            const size_t seq = cell->seq.load(std::memory_order_acquire);
            const intptr_t dif = (intptr_t)seq - (intptr_t)pos;
            if (dif == 0) {
                if (enqueue_pos_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    break;
                }
            } else if (dif < 0) {
                return false; // full
            } else {
                pos = enqueue_pos_.load(std::memory_order_relaxed);
            }
        }

        cell->data = data;
        cell->seq.store(pos + 1, std::memory_order_release);
        return true;
    }

    bool pop(T& data) {
        Cell* cell = nullptr;
        size_t pos = dequeue_pos_.load(std::memory_order_relaxed);

        for (;;) {
            cell = &cells_[pos & mask_];
            const size_t seq = cell->seq.load(std::memory_order_acquire);
            const intptr_t dif = (intptr_t)seq - (intptr_t)(pos + 1);
            if (dif == 0) {
                if (dequeue_pos_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    break;
                }
            } else if (dif < 0) {
                return false; // empty
            } else {
                pos = dequeue_pos_.load(std::memory_order_relaxed);
            }
        }

        data = cell->data;
        cell->seq.store(pos + Capacity, std::memory_order_release);
        return true;
    }

private:
    struct Cell {
        std::atomic<size_t> seq{0};
        T data{};
    };

    static constexpr size_t mask_ = Capacity - 1;
    alignas(64) std::array<Cell, Capacity> cells_{};
    alignas(64) std::atomic<size_t> enqueue_pos_{0};
    alignas(64) std::atomic<size_t> dequeue_pos_{0};
};
