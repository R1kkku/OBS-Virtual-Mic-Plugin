// shared/tests/SharedMemoryLayoutTest.cpp
//
// Validates SharedMemoryLayout struct sizes, offsets, and magic values.
// These tests are critical: a silent struct size change breaks the kernel driver.

#include "obs_virtual_mic/SharedMemoryLayout.h"
#include "obs_virtual_mic/IpcConstants.h"
#include "obs_virtual_mic/AudioFrame.h"

#include <gtest/gtest.h>
#include <cstdint>
#include <cstring>

using namespace obs_virtual_mic;

TEST(SharedMemoryLayout, HeaderSize)
{
    static_assert(sizeof(SharedMemoryHeader) == 64,
        "SharedMemoryHeader must be 64 bytes — kernel mapping depends on this");
    EXPECT_EQ(sizeof(SharedMemoryHeader), 64u);
}

TEST(SharedMemoryLayout, RingBufferControlSize)
{
    static_assert(sizeof(RingBufferControl) == 64,
        "RingBufferControl must be one cache line (64 bytes)");
    EXPECT_EQ(sizeof(RingBufferControl), 64u);
}

TEST(SharedMemoryLayout, AudioSlotPcmDataSize)
{
    // 1024 samples * 2 channels * 4 bytes = 8192
    EXPECT_EQ(kSlotPcmBytes, 8192u);
}

TEST(SharedMemoryLayout, AudioSlotTotalSize)
{
    // 4 (protocol) + 4 (count) + 8 (qpc) + 8192 (pcm) = 8208
    EXPECT_EQ(sizeof(AudioSlot), 8208u);
}

TEST(SharedMemoryLayout, MmfTotalBytesReasonable)
{
    // 128 (header+control) + 64 * 8208 = 128 + 525312 = 525440 bytes (~512 KB)
    EXPECT_EQ(kOffsetData, 128u);
    EXPECT_EQ(kMmfTotalBytes, 128u + kMmfSlotCount * sizeof(AudioSlot));
    // Must fit in a reasonable MMF (< 4MB)
    EXPECT_LT(kMmfTotalBytes, 4u * 1024u * 1024u);
}

TEST(SharedMemoryLayout, MagicValue)
{
    // "OBVM" in ASCII = 0x4F42564D
    EXPECT_EQ(kMagic, 0x4F42564Du);
    // Verify ASCII: O=0x4F, B=0x42, V=0x56, M=0x4D
    EXPECT_EQ((kMagic >> 24) & 0xFF, static_cast<uint32_t>('O'));
    EXPECT_EQ((kMagic >> 16) & 0xFF, static_cast<uint32_t>('B'));
    EXPECT_EQ((kMagic >>  8) & 0xFF, static_cast<uint32_t>('V'));
    EXPECT_EQ((kMagic      ) & 0xFF, static_cast<uint32_t>('M'));
}

TEST(SharedMemoryLayout, SlotCountPowerOfTwo)
{
    EXPECT_EQ(kMmfSlotCount & (kMmfSlotCount - 1), 0u)
        << "kMmfSlotCount must be a power of 2 for mask-based indexing";
}

TEST(SharedMemoryLayout, SlotMaskCorrect)
{
    EXPECT_EQ(kMmfSlotMask, kMmfSlotCount - 1);
    // Verify mask wraps correctly
    for (uint32_t i = 0; i < kMmfSlotCount * 3; ++i)
    {
        EXPECT_LT(i & kMmfSlotMask, kMmfSlotCount);
    }
}

TEST(SharedMemoryLayout, HeaderFieldsInitializeCorrectly)
{
    SharedMemoryHeader h{};
    h.magic            = kMagic;
    h.protocol_version = kProtocolVersion;
    h.sample_rate      = kSampleRate;
    h.channels         = kChannels;
    h.bytes_per_sample = kBytesPerSample;
    h.slot_count       = kMmfSlotCount;
    // reserved must be zero (checked by driver)
    for (auto v : h.reserved) EXPECT_EQ(v, 0u);
}

TEST(SharedMemoryLayout, AudioFrameCompatibleWithSlot)
{
    // AudioFrame::sample_count, protocol_version, timestamp_qpc must map to
    // AudioSlot's same-named fields.
    EXPECT_EQ(sizeof(AudioFrame::sample_count),       sizeof(AudioSlot::sample_count));
    EXPECT_EQ(sizeof(AudioFrame::protocol_version),   sizeof(AudioSlot::protocol_version));
    EXPECT_EQ(sizeof(AudioFrame::timestamp_qpc),      sizeof(AudioSlot::timestamp_qpc));
    // PCM data size must match
    EXPECT_EQ(sizeof(AudioFrame::samples),            kSlotPcmBytes);
}
