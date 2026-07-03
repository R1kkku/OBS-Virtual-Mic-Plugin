// shared/include/obs_virtual_mic/SharedMemoryLayout.h
//
// Defines the exact byte layout of the Memory-Mapped File (MMF) region shared
// between the OBS plugin (user mode) and the virtual audio driver (kernel mode).
//
// ┌─────────────────────────────────────────────────────────────────┐
// │ Offset 0   │ SharedMemoryHeader (64 bytes)                      │
// │            │ Magic, protocol version, format descriptor          │
// ├─────────────────────────────────────────────────────────────────┤
// │ Offset 64  │ RingBufferControl (64 bytes, one full cache line)  │
// │            │ write_pos, read_pos, drop_count (volatile LONGs)   │
// ├─────────────────────────────────────────────────────────────────┤
// │ Offset 128 │ RingBufferData (kSlotCount * kSlotBytes bytes)     │
// │            │ Circular array of AudioSlot structs                 │
// └─────────────────────────────────────────────────────────────────┘
//
// CRITICAL: Both the plugin (user mode) and driver (kernel mode) must include
// THIS EXACT header. Never duplicate or diverge these definitions. Any protocol
// change requires incrementing kProtocolVersion.
//
// Memory ordering on the shared ring buffer:
//   The MMF ring buffer uses VOLATILE LONG + InterlockedXxx on the kernel side
//   (C++ atomics are unavailable in kernel mode). On the user side, the IPC
//   thread uses volatile reads/writes via MemoryBarrier() or Interlocked APIs.
//   This guarantees acquire/release semantics on x86 (TSO model).
//   DO NOT use std::atomic here — this header is included by kernel code.
//
// Shared memory name: L"Local\\OBSVirtualMicSharedMem"
//   "Local\\" prefix: visible to processes in the same session (desktop).
//   The driver maps the same object via ZwCreateSection / ZwMapViewOfSection.
//
// Signaling:
//   Plugin IPC thread signals L"Local\\OBSVirtualMicDataEvent" (auto-reset)
//   after writing one or more slots. Driver DPC waits on this event to wake
//   the audio rendering thread.

#pragma once

#include <cstdint>

// Must compile in both user mode (C++20) and kernel mode (C, restricted C++)
// Use only fixed-width types, no STL, no exceptions, no virtual.

namespace obs_virtual_mic
{

// ── Protocol constants ────────────────────────────────────────────────────────

/// Bump on any breaking change to SharedMemoryLayout, AudioSlot, or
/// SharedMemoryHeader. Plugin and driver must agree or refuse to connect.
inline constexpr uint32_t kProtocolVersion = 1;

/// Magic bytes at offset 0 of the MMF. Validates the mapping is from this plugin.
/// ASCII "OBVM" = 0x4F42564D
inline constexpr uint32_t kMagic = 0x4F42564Du;

/// Shared object names — user-mode plugin uses CreateFileMapping/CreateEvent.
/// Kernel driver uses ZwCreateSection / ZwOpenEvent with OBJECT_ATTRIBUTES.
inline constexpr wchar_t kSharedMemoryName[] = L"Local\\OBSVirtualMicSharedMem";
inline constexpr wchar_t kDataEventName[]     = L"Local\\OBSVirtualMicDataReady";
inline constexpr wchar_t kHeartbeatName[]     = L"Local\\OBSVirtualMicHeartbeat";

// ── MMF ring buffer parameters ────────────────────────────────────────────────

/// Number of AudioSlot entries in the MMF ring buffer.
/// Must be power of 2. 64 slots × ~8KB/slot = ~512KB MMF data region.
/// At 48kHz / 1024 samples, one slot ≈ 21ms of audio. 64 slots ≈ 1.3s headroom.
inline constexpr uint32_t kMmfSlotCount = 64u;
static_assert((kMmfSlotCount & (kMmfSlotCount - 1)) == 0,
    "kMmfSlotCount must be a power of 2");
inline constexpr uint32_t kMmfSlotMask  = kMmfSlotCount - 1u;

/// Max samples per channel per slot (must match AudioFrame::kMaxSamplesPerChannel).
inline constexpr uint32_t kSlotMaxSamplesPerChannel = 1024u;
/// Channels in each slot (v1.0: stereo).
inline constexpr uint32_t kSlotChannels = 2u;
/// Bytes of PCM data per slot: 1024 * 2 * 4 = 8192
inline constexpr uint32_t kSlotPcmBytes =
    kSlotMaxSamplesPerChannel * kSlotChannels * sizeof(float);

// ── Structs ───────────────────────────────────────────────────────────────────

#pragma pack(push, 1)

/// Audio data slot in the MMF ring buffer.
/// Layout is byte-exact on both sides of the kernel boundary.
struct AudioSlot
{
    uint32_t protocol_version;   ///< Must equal kProtocolVersion; driver rejects otherwise.
    uint32_t sample_count;       ///< Valid samples per channel in pcm_data[].
    uint64_t timestamp_qpc;      ///< QPC ticks at OBS audio callback capture time.
    uint8_t  pcm_data[kSlotPcmBytes]; ///< Interleaved stereo float32 (L R L R ...).
};

/// Fixed-size header at offset 0 of the MMF.
/// Written once by the plugin at connection time; read-only for the driver.
struct SharedMemoryHeader
{
    uint32_t magic;              ///< Must equal kMagic (0x4F42564D).
    uint32_t protocol_version;   ///< Must equal kProtocolVersion.
    uint32_t sample_rate;        ///< e.g. 48000.
    uint16_t channels;           ///< e.g. 2.
    uint16_t bytes_per_sample;   ///< e.g. 4 (float32).
    uint32_t slot_count;         ///< kMmfSlotCount — redundant but useful for validation.
    uint32_t reserved[11];       ///< Pad to 64 bytes. Must be zero.
};
static_assert(sizeof(SharedMemoryHeader) == 64,
    "SharedMemoryHeader must be exactly 64 bytes");

/// Ring buffer control block at offset 64 of the MMF.
/// Fits in one 64-byte cache line.
/// write_pos: written only by plugin IPC thread.
/// read_pos:  written only by driver audio thread.
/// drop_count: incremented by plugin when SPSC overflows (diagnostic only).
struct RingBufferControl
{
    volatile long write_pos;   ///< Monotonically increasing; slot = write_pos & kMmfSlotMask.
    volatile long read_pos;    ///< Monotonically increasing; slot = read_pos  & kMmfSlotMask.
    volatile long drop_count;  ///< Total frames dropped at SPSC or MMF overflow.
    volatile long plugin_alive;///< Plugin writes 1 here as heartbeat; driver detects disconnect.
    uint8_t  _pad[48];         ///< Pad to 64 bytes.
};
static_assert(sizeof(RingBufferControl) == 64,
    "RingBufferControl must be exactly 64 bytes (one cache line)");

#pragma pack(pop)

// ── MMF region offsets ────────────────────────────────────────────────────────

inline constexpr uint32_t kOffsetHeader  = 0u;
inline constexpr uint32_t kOffsetControl = 64u;
inline constexpr uint32_t kOffsetData    = 128u;

/// Total MMF size in bytes.
inline constexpr uint32_t kMmfTotalBytes =
    kOffsetData + (kMmfSlotCount * sizeof(AudioSlot));

// Compile-time validation of slot struct size (avoids surprises at mapping time).
// AudioSlot: 4+4+8+8192 = 8208 bytes.
static_assert(sizeof(AudioSlot) == 4 + 4 + 8 + kSlotPcmBytes,
    "AudioSlot size mismatch — check packing");

} // namespace obs_virtual_mic
