// shared/include/obs_virtual_mic/SpscRingBuffer.h
//
// Single-Producer Single-Consumer lock-free ring buffer.
//
// Design notes:
//   - Capacity MUST be a power of 2. Enforced by static_assert.
//   - write_pos_ and read_pos_ are monotonically increasing (never wrapped).
//     Actual slot index = pos & kMask. Avoids ABA wrapping issues.
//   - write_pos_ and read_pos_ are on separate cache lines (alignas(64))
//     to prevent false sharing between producer and consumer threads.
//   - Memory ordering:
//       Producer: write_pos_ loaded relaxed (producer is sole writer).
//                 read_pos_  loaded acquire (see latest consumer progress).
//                 write_pos_ stored release (publish new data to consumer).
//       Consumer: read_pos_  loaded relaxed (consumer is sole writer).
//                 write_pos_ loaded acquire (see latest producer progress).
//                 read_pos_  stored release (publish new read pos to producer).
//     This is the minimal correct ordering for x86 and ARM. No seq_cst needed.
//   - NO virtual dispatch. Concrete template — inlined by the compiler.
//   - Intended hot path: audio callback (producer) → IPC thread (consumer).
//     The audio callback MUST NOT do any other work.
//
// Usage:
//   using AudioBuffer = obs_virtual_mic::SpscRingBuffer<AudioFrame, 16>;
//   AudioBuffer buf;                         // zero-initialized
//
//   // Producer (OBS audio callback):
//   if (!buf.try_push(frame)) { /* overrun — increment dropped counter */ }
//
//   // Consumer (IPC thread):
//   AudioFrame out;
//   while (buf.try_pop(out)) { forward_to_shared_memory(out); }

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace obs_virtual_mic
{

/// Lock-free SPSC ring buffer.
///
/// @tparam T         Element type. Must be trivially copyable (no heap, no
///                   exceptions, safe to memcpy across thread boundary).
/// @tparam Capacity  Number of slots. MUST be a power of 2.
template<typename T, std::size_t Capacity>
class SpscRingBuffer
{
    static_assert(std::is_trivially_copyable_v<T>,
        "SpscRingBuffer<T>: T must be trivially copyable. "
        "Heap allocations and exceptions are forbidden on the real-time audio path.");

    static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0,
        "SpscRingBuffer<T, Capacity>: Capacity must be a power of 2 (e.g. 16, 32, 64).");

    static constexpr std::size_t kMask = Capacity - 1;

public:
    SpscRingBuffer() noexcept = default;

    // Non-copyable, non-movable. Ring buffers are shared by pointer/reference.
    SpscRingBuffer(const SpscRingBuffer&)            = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;
    SpscRingBuffer(SpscRingBuffer&&)                 = delete;
    SpscRingBuffer& operator=(SpscRingBuffer&&)      = delete;

    // ── Producer API (call from ONE producer thread only) ─────────────────────

    /// Attempts to push one element.
    /// Returns true on success, false if the buffer is full.
    /// Safe to call from a real-time audio callback — no allocation, no lock.
    [[nodiscard]] bool try_push(const T& item) noexcept
    {
        const std::size_t write = write_pos_.load(std::memory_order_relaxed);
        const std::size_t read  = read_pos_.load(std::memory_order_acquire);

        if (write - read == Capacity)
        {
            return false; // buffer full — caller should increment a drop counter
        }

        buffer_[write & kMask] = item;

        // Release: makes the written data visible to the consumer before
        // the updated write_pos_ is published.
        write_pos_.store(write + 1, std::memory_order_release);
        return true;
    }

    // ── Consumer API (call from ONE consumer thread only) ─────────────────────

    /// Attempts to pop one element into @p item.
    /// Returns true on success, false if the buffer is empty.
    [[nodiscard]] bool try_pop(T& item) noexcept
    {
        const std::size_t read  = read_pos_.load(std::memory_order_relaxed);
        const std::size_t write = write_pos_.load(std::memory_order_acquire);

        if (read == write)
        {
            return false; // buffer empty
        }

        item = buffer_[read & kMask];

        // Release: makes the slot available for the producer before
        // the updated read_pos_ is published.
        read_pos_.store(read + 1, std::memory_order_release);
        return true;
    }

    // ── Diagnostics (approximate — may race in normal use) ────────────────────

    /// Approximate number of elements available to read.
    /// Safe to call from either thread for monitoring/metrics only.
    [[nodiscard]] std::size_t size_approx() const noexcept
    {
        const std::size_t write = write_pos_.load(std::memory_order_acquire);
        const std::size_t read  = read_pos_.load(std::memory_order_acquire);
        return write - read; // unsigned — wraps correctly even if read > write snapshot
    }

    /// Returns true if the buffer appears empty (approximate).
    [[nodiscard]] bool empty_approx() const noexcept
    {
        return size_approx() == 0;
    }

    /// Maximum number of elements the buffer can hold.
    [[nodiscard]] static constexpr std::size_t capacity() noexcept
    {
        return Capacity;
    }

private:
    // write_pos_ owned by producer; placed on its own cache line.
    alignas(64) std::atomic<std::size_t> write_pos_{0};

    // read_pos_ owned by consumer; separate cache line to prevent false sharing.
    alignas(64) std::atomic<std::size_t> read_pos_{0};

    // Data storage. Placed after the atomics to avoid aliasing the hot
    // control variables. Size = Capacity * sizeof(T) bytes.
    alignas(64) std::array<T, Capacity> buffer_{};
};

} // namespace obs_virtual_mic
