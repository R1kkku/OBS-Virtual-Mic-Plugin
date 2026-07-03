// shared/include/obs_virtual_mic/AudioFrame.h
//
// AudioFrame: fixed-size POD struct representing one audio callback's worth
// of interleaved stereo float32 PCM data.
//
// Design constraints:
//   - Must be trivially copyable (required by SpscRingBuffer<T>).
//   - Must cross the user-mode ↔ kernel-mode boundary in SharedMemoryLayout.
//     Fields are sized and aligned to avoid any platform-specific padding.
//   - #pragma pack used on the shared memory version (SharedMemoryLayout.h).
//     AudioFrame itself uses natural alignment — it is copied into the packed
//     shared memory region by the IPC thread, not mapped directly.
//   - sample_count is variable (OBS may deliver 1024 or 960 samples/callback
//     depending on encoding and mix). kMaxSamplesPerChannel provides the
//     upper bound.
//
// Audio format for v1.0:
//   Sample rate : 48000 Hz
//   Channels    : 2 (stereo, interleaved: L R L R ...)
//   Bit depth   : 32-bit float
//   Frame size  : sample_count * kChannels * sizeof(float) bytes
//
// Interleaving layout (matches WASAPI WAVEFORMATEX interleaved stereo):
//   samples[0] = Ch0 (Left),  samples[1] = Ch1 (Right),
//   samples[2] = Ch0 (Left),  samples[3] = Ch1 (Right), ...
//
// OBS delivers audio in planar format (separate float* per channel). The
// plugin's audio callback interleaves them into this struct before pushing
// to the SPSC ring buffer. This is the only copy on the hot path.

#pragma once

#include <cstdint>

namespace obs_virtual_mic
{

/// v1.0 fixed audio format constants. Changing these requires a protocol
/// version bump in SharedMemoryLayout.
inline constexpr uint32_t kSampleRate        = 48000;
inline constexpr uint16_t kChannels          = 2;
inline constexpr uint16_t kBytesPerSample    = 4; // float32
inline constexpr uint32_t kMaxSamplesPerChannel = 1024; // upper bound per OBS callback

/// One audio frame delivered by OBS and forwarded through the SPSC buffer.
///
/// Total size: 4 + 4 + 8 + (1024 * 2 * 4) = 8208 bytes
/// At 16 slots: SpscRingBuffer<AudioFrame, 16> = ~128 KB — fits in L2 cache.
struct AudioFrame
{
    /// Number of valid samples per channel in this frame.
    /// Typically 1024 at 48kHz but may vary. Range: [1, kMaxSamplesPerChannel].
    uint32_t sample_count;

    /// Protocol version. Must match SharedMemoryLayout::kProtocolVersion.
    /// Mismatch → driver rejects frame and logs an error.
    uint32_t protocol_version;

    /// Timestamp from QueryPerformanceCounter() captured at the OBS audio
    /// callback entry point. Used for latency measurement and synchronization.
    /// IPC thread does NOT re-stamp — preserves original capture time.
    uint64_t timestamp_qpc;

    /// Interleaved stereo float32 PCM: L R L R L R ...
    /// Only [0 .. sample_count * kChannels - 1] are valid.
    float samples[kMaxSamplesPerChannel * kChannels];
};

static_assert(sizeof(float) == kBytesPerSample,
    "float must be 32-bit on this platform");

} // namespace obs_virtual_mic
