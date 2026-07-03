// shared/tests/IpcThreadTest.cpp
//
// Tests IpcThread using a mock ShmWriter that satisfies ShmWritable.
// No real MMF, no real driver, no real event — pure in-process test.
//
// What is tested:
//   - start() / stop() lifecycle
//   - Frames pushed to SPSC are forwarded to write_slot()
//   - Signal (SetEvent) is sent after a batch write
//   - frames_forwarded() counter increments correctly
//   - MMF-full drops are counted (write_slot returns false)
//   - stop() drains remaining SPSC frames before returning
//   - Double-stop is safe

#include "../src/IpcThread.h"
#include "obs_virtual_mic/SharedMemoryLayout.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using namespace obs_virtual_mic;

// ── Mock ShmWriter ────────────────────────────────────────────────────────────
// Satisfies the ShmWritable concept. Counts writes, stores last frame,
// can simulate a full MMF ring buffer.

struct MockShmWriter
{
    std::atomic<int> write_count{0};
    std::atomic<int> drop_count{0};
    AudioFrame       last_frame{};
    bool             simulate_full{false};
    HANDLE           event{INVALID_HANDLE_VALUE};
    bool             valid{true};

    MockShmWriter()
    {
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }

    ~MockShmWriter()
    {
        if (event != INVALID_HANDLE_VALUE) CloseHandle(event);
    }

    [[nodiscard]] bool write_slot(const AudioFrame& f) noexcept
    {
        if (simulate_full)
        {
            drop_count.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        last_frame = f;
        write_count.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    [[nodiscard]] HANDLE data_event() const noexcept { return event; }
    [[nodiscard]] bool   is_valid()   const noexcept { return valid; }
    void update_heartbeat() noexcept {}
};

// Verify MockShmWriter satisfies the concept at compile time.
static_assert(ShmWritable<MockShmWriter>);

// ── Convenience alias ─────────────────────────────────────────────────────────

static constexpr std::size_t kTestSpscCap = 32;
using TestIpcThread = IpcThread<kTestSpscCap, MockShmWriter>;
using TestSpsc      = SpscRingBuffer<AudioFrame, kTestSpscCap>;

static AudioFrame make_test_frame(uint32_t seq = 0)
{
    AudioFrame f{};
    f.sample_count     = 1024;
    f.protocol_version = kProtocolVersion;
    f.timestamp_qpc    = static_cast<uint64_t>(seq);
    return f;
}

// ── Lifecycle ─────────────────────────────────────────────────────────────────

TEST(IpcThread, StartStop)
{
    TestSpsc       spsc;
    MockShmWriter  shm;
    TestIpcThread  ipc{spsc, shm};

    EXPECT_FALSE(ipc.is_running());
    ipc.start();
    EXPECT_TRUE(ipc.is_running());
    ipc.stop();
    EXPECT_FALSE(ipc.is_running());
}

TEST(IpcThread, DoubleStopIsSafe)
{
    TestSpsc      spsc;
    MockShmWriter shm;
    TestIpcThread ipc{spsc, shm};

    ipc.start();
    ipc.stop();
    EXPECT_NO_FATAL_FAILURE(ipc.stop());
}

TEST(IpcThread, DestructorStopsThread)
{
    TestSpsc      spsc;
    MockShmWriter shm;
    {
        TestIpcThread ipc{spsc, shm};
        ipc.start();
        // destructor fires here — must join the thread
    }
    SUCCEED();
}

// ── Frame forwarding ──────────────────────────────────────────────────────────

TEST(IpcThread, FramesPushedToSpscAreForwarded)
{
    TestSpsc      spsc;
    MockShmWriter shm;
    TestIpcThread ipc{spsc, shm};

    ipc.start();

    // Push 5 frames
    for (int i = 0; i < 5; ++i)
    {
        AudioFrame f = make_test_frame(i);
        while (!spsc.try_push(f)) { /* spin if full */ }
    }

    // Wait for IPC thread to drain (max 50ms)
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (shm.write_count.load() < 5 &&
           std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    ipc.stop();

    EXPECT_EQ(shm.write_count.load(), 5);
    EXPECT_EQ(ipc.frames_forwarded(), 5u);
}

TEST(IpcThread, StopDrainsRemainingFrames)
{
    // Push frames THEN call stop() immediately.
    // stop() must drain the remaining SPSC frames via final_drain.
    TestSpsc      spsc;
    MockShmWriter shm;
    TestIpcThread ipc{spsc, shm};

    ipc.start();

    for (int i = 0; i < 10; ++i)
    {
        AudioFrame f = make_test_frame(i);
        while (!spsc.try_push(f)) {}
    }

    ipc.stop(); // includes final drain

    // All 10 frames must have reached the mock writer.
    EXPECT_EQ(ipc.frames_forwarded(), 10u);
    EXPECT_EQ(shm.write_count.load(), 10);
}

TEST(IpcThread, CountsDropsWhenMmfFull)
{
    TestSpsc      spsc;
    MockShmWriter shm;
    shm.simulate_full = true; // write_slot always returns false

    TestIpcThread ipc{spsc, shm};
    ipc.start();

    AudioFrame f = make_test_frame();
    for (int i = 0; i < 4; ++i) while (!spsc.try_push(f)) {}

    // Give IPC thread time to process
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ipc.stop();

    // frames_forwarded stays 0 (write_slot returned false)
    EXPECT_EQ(ipc.frames_forwarded(), 0u);
    // Drop counter in MockShmWriter should have incremented
    EXPECT_GE(shm.drop_count.load(), 4);
}

// ── Event signaling ───────────────────────────────────────────────────────────

TEST(IpcThread, SignalsEventAfterWrite)
{
    TestSpsc      spsc;
    MockShmWriter shm;
    TestIpcThread ipc{spsc, shm};

    ipc.start();

    // Reset event to known unsignaled state
    ResetEvent(shm.event);

    AudioFrame f = make_test_frame();
    ASSERT_TRUE(spsc.try_push(f));

    // Event should be signaled within 10ms
    DWORD result = WaitForSingleObject(shm.event, 10);
    ipc.stop();

    EXPECT_EQ(result, WAIT_OBJECT_0) << "Event was not signaled within 10ms";
}
