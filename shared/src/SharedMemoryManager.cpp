// shared/src/SharedMemoryManager.cpp

#include "SharedMemoryManager.h"

#include <cassert>
#include <cstring>
#include <string>

#include "obs_virtual_mic/IpcConstants.h"
#include "obs_virtual_mic/Version.h"

namespace obs_virtual_mic
{

// ── Construction / Destruction ────────────────────────────────────────────────

SharedMemoryManager::SharedMemoryManager(LoggerPtr logger)
    : logger_{logger ? std::move(logger) : make_null_logger()}
{
}

SharedMemoryManager::~SharedMemoryManager()
{
    close();
}

// ── Lifecycle ─────────────────────────────────────────────────────────────────

Result<void> SharedMemoryManager::create() noexcept
{
    if (is_valid())
    {
        logger_->warn("SharedMemoryManager::create() called while already valid — closing first");
        close();
    }

    // ── Create data-ready event ───────────────────────────────────────────────
    // Auto-reset: one WaitForSingleObject call in the driver consumes one signal.
    // Named "Local\..." — accessible within this Windows session (no elevation needed).
    data_event_ = CreateEventW(
        nullptr,  // no special security
        FALSE,    // auto-reset
        FALSE,    // initially unsignaled
        kDataEventName);

    if (!data_event_)
    {
        DWORD err = GetLastError();
        logger_->error("SharedMemoryManager: CreateEvent failed");
        return Result<void>::fail(err);
    }

    // ── Create memory-mapped file ─────────────────────────────────────────────
    // PAGE_READWRITE: plugin writes, driver reads.
    // INVALID_HANDLE_VALUE as hFile: backed by the system paging file (no disk file).
    mapping_handle_ = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,           // default security
        PAGE_READWRITE,
        0,                 // size high DWORD (< 4GB)
        kMmfTotalBytes,    // size low DWORD
        kSharedMemoryName);

    if (!mapping_handle_)
    {
        DWORD err = GetLastError();
        logger_->error("SharedMemoryManager: CreateFileMapping failed");
        CloseHandle(data_event_);
        data_event_ = nullptr;
        return Result<void>::fail(err);
    }

    // ── Map into process address space ────────────────────────────────────────
    view_ = MapViewOfFile(
        mapping_handle_,
        FILE_MAP_ALL_ACCESS,
        0, 0,              // offset = 0
        kMmfTotalBytes);

    if (!view_)
    {
        DWORD err = GetLastError();
        logger_->error("SharedMemoryManager: MapViewOfFile failed");
        CloseHandle(mapping_handle_);
        mapping_handle_ = nullptr;
        CloseHandle(data_event_);
        data_event_ = nullptr;
        return Result<void>::fail(err);
    }

    // ── Zero the entire region ────────────────────────────────────────────────
    // CreateFileMapping of a paging-file-backed section is zero-initialized by
    // Windows, but zero explicitly to document intent and avoid stale data on
    // re-connect within the same session (if the named mapping persists).
    std::memset(view_, 0, kMmfTotalBytes);

    // ── Write SharedMemoryHeader ──────────────────────────────────────────────
    SharedMemoryHeader* hdr = header();
    hdr->magic            = kMagic;
    hdr->protocol_version = kProtocolVersion;
    hdr->sample_rate      = kSampleRate;
    hdr->channels         = kChannels;
    hdr->bytes_per_sample = kBytesPerSample;
    hdr->slot_count       = kMmfSlotCount;
    // reserved[] already zero from memset above

    // ── Initialize control block ──────────────────────────────────────────────
    RingBufferControl* ctrl = control();
    InterlockedExchange(&ctrl->write_pos,    0L);
    InterlockedExchange(&ctrl->read_pos,     0L);
    InterlockedExchange(&ctrl->drop_count,   0L);
    InterlockedExchange(&ctrl->plugin_alive, 1L);

    // Full memory barrier: ensure header and control writes are visible to the
    // driver before any IOCTL_CONNECT response is processed.
    MemoryBarrier();

    logger_->info("SharedMemoryManager: MMF created successfully ("
                  + std::to_string(kMmfTotalBytes / 1024) + " KB, "
                  + std::to_string(kMmfSlotCount) + " slots)");

    return Result<void>::ok();
}

void SharedMemoryManager::close() noexcept
{
    if (view_)
    {
        // Signal disconnection to driver before unmapping
        if (control())
        {
            InterlockedExchange(&control()->plugin_alive, 0L);
            MemoryBarrier();
        }
        UnmapViewOfFile(view_);
        view_ = nullptr;
    }

    if (mapping_handle_)
    {
        CloseHandle(mapping_handle_);
        mapping_handle_ = nullptr;
    }

    if (data_event_)
    {
        CloseHandle(data_event_);
        data_event_ = nullptr;
    }

    logger_->debug("SharedMemoryManager: closed");
}

bool SharedMemoryManager::is_valid() const noexcept
{
    return view_ != nullptr && mapping_handle_ != nullptr && data_event_ != nullptr;
}

// ── Audio slot writer ─────────────────────────────────────────────────────────

bool SharedMemoryManager::write_slot(const AudioFrame& frame) noexcept
{
    assert(is_valid() && "write_slot called before create()");

    RingBufferControl* ctrl = control();

    // Acquire: read the latest read_pos from the driver (consumer).
    long write = InterlockedCompareExchange(&ctrl->write_pos, 0L, 0L);
    long read  = InterlockedCompareExchange(&ctrl->read_pos,  0L, 0L);

    // Full: driver hasn't consumed the oldest slot yet.
    if (static_cast<uint32_t>(write - read) >= kMmfSlotCount)
    {
        InterlockedIncrement(&ctrl->drop_count);
        return false;
    }

    // Write the audio slot.
    const uint32_t idx   = static_cast<uint32_t>(write) & kMmfSlotMask;
    AudioSlot*     dst   = slot(idx);
    dst->protocol_version = kProtocolVersion;
    dst->sample_count     = frame.sample_count;
    dst->timestamp_qpc    = frame.timestamp_qpc;

    // Copy only the valid PCM bytes (sample_count * kChannels * sizeof(float)).
    const size_t pcm_bytes = static_cast<size_t>(frame.sample_count)
                             * kChannels * sizeof(float);
    std::memcpy(dst->pcm_data, frame.samples, pcm_bytes);

    // Release: make slot data visible before incrementing write_pos.
    // MemoryBarrier() provides a full fence on x86. On ARM64 this matters more.
    MemoryBarrier();
    InterlockedIncrement(&ctrl->write_pos);

    return true;
}

// ── Diagnostics ───────────────────────────────────────────────────────────────

HANDLE SharedMemoryManager::data_event() const noexcept
{
    return data_event_;
}

uint32_t SharedMemoryManager::drop_count_approx() const noexcept
{
    if (!is_valid()) return 0;
    return static_cast<uint32_t>(
        InterlockedCompareExchange(
            const_cast<volatile LONG*>(&control()->drop_count), 0L, 0L));
}

uint32_t SharedMemoryManager::buffer_fill_pct_approx() const noexcept
{
    if (!is_valid()) return 0;

    const RingBufferControl* ctrl = control();
    long write = InterlockedCompareExchange(
        const_cast<volatile LONG*>(&ctrl->write_pos), 0L, 0L);
    long read  = InterlockedCompareExchange(
        const_cast<volatile LONG*>(&ctrl->read_pos),  0L, 0L);

    const uint32_t used = static_cast<uint32_t>(write - read);
    return (used * 100u) / kMmfSlotCount;
}

void SharedMemoryManager::update_heartbeat() noexcept
{
    if (is_valid())
    {
        InterlockedExchange(&control()->plugin_alive, 1L);
    }
}

// ── Private accessors ─────────────────────────────────────────────────────────

SharedMemoryHeader* SharedMemoryManager::header() noexcept
{
    return static_cast<SharedMemoryHeader*>(view_);
}

const SharedMemoryHeader* SharedMemoryManager::header() const noexcept
{
    return static_cast<const SharedMemoryHeader*>(view_);
}

RingBufferControl* SharedMemoryManager::control() noexcept
{
    return reinterpret_cast<RingBufferControl*>(
        static_cast<uint8_t*>(view_) + kOffsetControl);
}

const RingBufferControl* SharedMemoryManager::control() const noexcept
{
    return reinterpret_cast<const RingBufferControl*>(
        static_cast<const uint8_t*>(view_) + kOffsetControl);
}

AudioSlot* SharedMemoryManager::slot(uint32_t idx) noexcept
{
    assert(idx < kMmfSlotCount);
    return reinterpret_cast<AudioSlot*>(
        static_cast<uint8_t*>(view_) + kOffsetData) + idx;
}

const AudioSlot* SharedMemoryManager::slot(uint32_t idx) const noexcept
{
    assert(idx < kMmfSlotCount);
    return reinterpret_cast<const AudioSlot*>(
        static_cast<const uint8_t*>(view_) + kOffsetData) + idx;
}

} // namespace obs_virtual_mic
