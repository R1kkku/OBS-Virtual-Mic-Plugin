// shared/tests/SharedMemoryManagerTest.cpp
//
// Tests SharedMemoryManager without the driver:
//   - create() / close() lifecycle
//   - Header fields written correctly
//   - write_slot() increments write_pos
//   - write_slot() returns false when MMF ring buffer is full
//   - drop_count incremented on full
//   - buffer_fill_pct_approx() accuracy
//   - Heartbeat field updated
//   - Re-create after close

#include "../src/SharedMemoryManager.h"

#include <gtest/gtest.h>

#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using namespace obs_virtual_mic;

// ── Helper: build a valid AudioFrame ──────────────────────────────────────────
static AudioFrame make_frame(uint32_t sample_count = 1024, uint64_t qpc = 12345)
{
    AudioFrame f{};
    f.sample_count     = sample_count;
    f.protocol_version = kProtocolVersion;
    f.timestamp_qpc    = qpc;
    for (uint32_t i = 0; i < sample_count * kChannels; ++i)
        f.samples[i] = static_cast<float>(i) * 0.001f;
    return f;
}

// ── Lifecycle tests ───────────────────────────────────────────────────────────

TEST(SharedMemoryManager, CreateAndCloseSucceeds)
{
    SharedMemoryManager smm;
    EXPECT_FALSE(smm.is_valid());

    auto r = smm.create();
    ASSERT_TRUE(r.success()) << "create() failed: " << r.error_message();
    EXPECT_TRUE(smm.is_valid());
    EXPECT_NE(smm.data_event(), nullptr);

    smm.close();
    EXPECT_FALSE(smm.is_valid());
}

TEST(SharedMemoryManager, DoubleCloseIsSafe)
{
    SharedMemoryManager smm;
    auto r = smm.create();
    ASSERT_TRUE(r.success());
    smm.close();
    EXPECT_NO_FATAL_FAILURE(smm.close()); // second close must not crash
}

TEST(SharedMemoryManager, ReCreateAfterClose)
{
    SharedMemoryManager smm;
    ASSERT_TRUE(smm.create().success());
    smm.close();
    // MMF name is released after close — re-create should succeed.
    ASSERT_TRUE(smm.create().success());
    smm.close();
}

// ── Header validation ─────────────────────────────────────────────────────────

TEST(SharedMemoryManager, HeaderFieldsCorrect)
{
    SharedMemoryManager smm;
    ASSERT_TRUE(smm.create().success());

    // Open the same MMF by name and read the header independently.
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedMemoryName);
    ASSERT_NE(h, nullptr) << "OpenFileMapping failed: " << GetLastError();

    void* view = MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(SharedMemoryHeader));
    ASSERT_NE(view, nullptr);

    const auto* hdr = static_cast<const SharedMemoryHeader*>(view);
    EXPECT_EQ(hdr->magic,            kMagic);
    EXPECT_EQ(hdr->protocol_version, kProtocolVersion);
    EXPECT_EQ(hdr->sample_rate,      kSampleRate);
    EXPECT_EQ(hdr->channels,         kChannels);
    EXPECT_EQ(hdr->bytes_per_sample, kBytesPerSample);
    EXPECT_EQ(hdr->slot_count,       kMmfSlotCount);
    for (auto v : hdr->reserved) EXPECT_EQ(v, 0u);

    UnmapViewOfFile(view);
    CloseHandle(h);
    smm.close();
}

// ── write_slot ────────────────────────────────────────────────────────────────

TEST(SharedMemoryManager, WriteSlotAdvancesWritePos)
{
    SharedMemoryManager smm;
    ASSERT_TRUE(smm.create().success());

    // Open control block via second mapping view.
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedMemoryName);
    ASSERT_NE(h, nullptr);
    void* view = MapViewOfFile(h, FILE_MAP_READ, 0, 0, kMmfTotalBytes);
    ASSERT_NE(view, nullptr);

    const auto* ctrl = reinterpret_cast<const RingBufferControl*>(
        static_cast<const uint8_t*>(view) + kOffsetControl);

    EXPECT_EQ(ctrl->write_pos, 0L);

    AudioFrame f = make_frame();
    EXPECT_TRUE(smm.write_slot(f));
    EXPECT_EQ(ctrl->write_pos, 1L);

    EXPECT_TRUE(smm.write_slot(f));
    EXPECT_EQ(ctrl->write_pos, 2L);

    UnmapViewOfFile(view);
    CloseHandle(h);
    smm.close();
}

TEST(SharedMemoryManager, WriteSlotDataCorrect)
{
    SharedMemoryManager smm;
    ASSERT_TRUE(smm.create().success());

    AudioFrame f = make_frame(512, 999999);
    ASSERT_TRUE(smm.write_slot(f));

    // Verify slot 0 content via second mapping.
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedMemoryName);
    ASSERT_NE(h, nullptr);
    void* view = MapViewOfFile(h, FILE_MAP_READ, 0, 0, kMmfTotalBytes);
    ASSERT_NE(view, nullptr);

    const auto* s0 = reinterpret_cast<const AudioSlot*>(
        static_cast<const uint8_t*>(view) + kOffsetData);

    EXPECT_EQ(s0->protocol_version, kProtocolVersion);
    EXPECT_EQ(s0->sample_count,     512u);
    EXPECT_EQ(s0->timestamp_qpc,    999999ull);
    EXPECT_FLOAT_EQ(reinterpret_cast<const float*>(s0->pcm_data)[0], f.samples[0]);
    EXPECT_FLOAT_EQ(reinterpret_cast<const float*>(s0->pcm_data)[1], f.samples[1]);

    UnmapViewOfFile(view);
    CloseHandle(h);
    smm.close();
}

TEST(SharedMemoryManager, WriteSlotReturnsFalseWhenFull)
{
    SharedMemoryManager smm;
    ASSERT_TRUE(smm.create().success());

    AudioFrame f = make_frame();

    // Fill all kMmfSlotCount slots (read_pos stays at 0 — no consumer).
    for (uint32_t i = 0; i < kMmfSlotCount; ++i)
    {
        ASSERT_TRUE(smm.write_slot(f)) << "slot " << i << " should succeed";
    }

    // Next write must fail (full).
    EXPECT_FALSE(smm.write_slot(f));

    // drop_count must be 1.
    EXPECT_EQ(smm.drop_count_approx(), 1u);

    smm.close();
}

// ── Buffer fill ───────────────────────────────────────────────────────────────

TEST(SharedMemoryManager, BufferFillPctApprox)
{
    SharedMemoryManager smm;
    ASSERT_TRUE(smm.create().success());
    EXPECT_EQ(smm.buffer_fill_pct_approx(), 0u);

    AudioFrame f = make_frame();
    for (uint32_t i = 0; i < kMmfSlotCount / 2; ++i) (void)smm.write_slot(f);
    EXPECT_EQ(smm.buffer_fill_pct_approx(), 50u);

    smm.close();
}

// ── Heartbeat ─────────────────────────────────────────────────────────────────

TEST(SharedMemoryManager, HeartbeatUpdatesPluginAlive)
{
    SharedMemoryManager smm;
    ASSERT_TRUE(smm.create().success());

    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedMemoryName);
    ASSERT_NE(h, nullptr);
    void* view = MapViewOfFile(h, FILE_MAP_READ, 0, 0,
                               kOffsetControl + sizeof(RingBufferControl));
    ASSERT_NE(view, nullptr);

    const auto* ctrl = reinterpret_cast<const RingBufferControl*>(
        static_cast<const uint8_t*>(view) + kOffsetControl);

    // After create(), plugin_alive should already be 1.
    EXPECT_EQ(ctrl->plugin_alive, 1L);

    // After close(), plugin_alive goes to 0.
    smm.close();
    EXPECT_EQ(ctrl->plugin_alive, 0L);

    UnmapViewOfFile(view);
    CloseHandle(h);
}
