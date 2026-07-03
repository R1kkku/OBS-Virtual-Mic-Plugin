// tests for SpscRingBuffer
// shared/tests/SpscRingBufferTest.cpp
//
// Tests cover:
//   - Basic push/pop
//   - Full buffer (try_push returns false)
//   - Empty buffer (try_pop returns false)
//   - Capacity boundary: exactly Capacity pushes succeeds, Capacity+1 fails
//   - SPSC concurrent stress test (producer/consumer threads)
//   - size_approx accuracy
//   - Non-overwriting on overflow (old data preserved)

#include "obs_virtual_mic/SpscRingBuffer.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using namespace obs_virtual_mic;

// ── Helpers ───────────────────────────────────────────────────────────────────

struct TestFrame
{
    uint64_t seq;
    float    value;
};
static_assert(std::is_trivially_copyable_v<TestFrame>);

// ── Basic functionality ───────────────────────────────────────────────────────

TEST(SpscRingBuffer, PushPopRoundtrip)
{
    SpscRingBuffer<TestFrame, 8> buf;

    TestFrame in{42, 3.14f};
    ASSERT_TRUE(buf.try_push(in));

    TestFrame out{};
    ASSERT_TRUE(buf.try_pop(out));
    EXPECT_EQ(out.seq,   42u);
    EXPECT_FLOAT_EQ(out.value, 3.14f);
}

TEST(SpscRingBuffer, EmptyPopReturnsFalse)
{
    SpscRingBuffer<TestFrame, 8> buf;
    TestFrame out{};
    EXPECT_FALSE(buf.try_pop(out));
}

TEST(SpscRingBuffer, FullPushReturnsFalse)
{
    SpscRingBuffer<TestFrame, 4> buf;

    // Fill all 4 slots
    for (uint64_t i = 0; i < 4; ++i)
    {
        ASSERT_TRUE(buf.try_push({i, 0.0f})) << "push " << i << " should succeed";
    }
    // Fifth push must fail
    EXPECT_FALSE(buf.try_push({99, 0.0f}));
}

TEST(SpscRingBuffer, CapacityBoundary)
{
    SpscRingBuffer<int, 16> buf;
    for (int i = 0; i < 16; ++i) ASSERT_TRUE(buf.try_push(i));
    EXPECT_FALSE(buf.try_push(999));  // full

    int v = 0;
    for (int i = 0; i < 16; ++i)
    {
        ASSERT_TRUE(buf.try_pop(v));
        EXPECT_EQ(v, i);
    }
    EXPECT_FALSE(buf.try_pop(v));    // empty
}

TEST(SpscRingBuffer, WrapAround)
{
    // Push/pop more than Capacity items to exercise index wrap.
    SpscRingBuffer<int, 8> buf;
    for (int round = 0; round < 4; ++round)
    {
        for (int i = 0; i < 8; ++i) ASSERT_TRUE(buf.try_push(round * 8 + i));
        int v = 0;
        for (int i = 0; i < 8; ++i)
        {
            ASSERT_TRUE(buf.try_pop(v));
            EXPECT_EQ(v, round * 8 + i);
        }
    }
}

TEST(SpscRingBuffer, SizeApprox)
{
    SpscRingBuffer<int, 16> buf;
    EXPECT_EQ(buf.size_approx(), 0u);

    for (int i = 0; i < 7; ++i) (void)buf.try_push(i);
    EXPECT_EQ(buf.size_approx(), 7u);
}

TEST(SpscRingBuffer, CapacityConstexpr)
{
    SpscRingBuffer<int, 32> buf;
    static_assert(decltype(buf)::capacity() == 32);
    EXPECT_EQ(buf.capacity(), 32u);
}

// ── Concurrent stress test ────────────────────────────────────────────────────
// One producer thread, one consumer thread. Verifies no data is lost or
// corrupted across 1 million items without any external synchronization.

TEST(SpscRingBuffer, ConcurrentSpscStress)
{
    static constexpr std::size_t kItems    = 1'000'000;
    static constexpr std::size_t kCapacity = 1024;

    SpscRingBuffer<uint64_t, kCapacity> buf;

    std::atomic<bool> done{false};
    std::vector<uint64_t> received;
    received.reserve(kItems);

    // Consumer thread
    std::thread consumer([&]
    {
        uint64_t item = 0;
        while (!done.load(std::memory_order_acquire) || !buf.empty_approx())
        {
            if (buf.try_pop(item)) received.push_back(item);
        }
        // Drain any remaining items
        while (buf.try_pop(item)) received.push_back(item);
    });

    // Producer (this thread)
    for (uint64_t i = 0; i < kItems; ++i)
    {
        while (!buf.try_push(i)) { /* spin on full */ }
    }
    done.store(true, std::memory_order_release);

    consumer.join();

    ASSERT_EQ(received.size(), kItems);
    for (uint64_t i = 0; i < kItems; ++i)
    {
        ASSERT_EQ(received[i], i) << "mismatch at index " << i;
    }
}
