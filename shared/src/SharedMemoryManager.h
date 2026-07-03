// shared/src/SharedMemoryManager.h
//
// User-mode MMF (Memory-Mapped File) owner for the OBS Virtual Mic IPC channel.
//
// Responsibilities:
//   - Create the named MMF region (CreateFileMapping)
//   - Map it into process address space (MapViewOfFile)
//   - Write SharedMemoryHeader at offset 0 (once, at connection time)
//   - Provide write_slot() for the IpcThread to copy AudioFrames into the ring
//   - Provide approximate statistics for the UI thread (read-only, no lock)
//   - Create and own the data-ready event (auto-reset)
//
// Thread safety:
//   - write_slot(): called from IpcThread only. NOT thread-safe with itself.
//     Multiple simultaneous writers are undefined behavior (SPSC: one writer).
//   - close(): must be called from the same thread as create(). NOT called
//     concurrently with write_slot().
//   - drop_count_approx(), buffer_fill_pct(): safe to read from UI thread
//     (reads volatile LONG — approximate, may lag by one iteration).
//
// Kernel interaction:
//   The driver opens the same MMF by name via ZwOpenSection. The data-ready
//   event is opened by the driver via ZwOpenEvent. The plugin never directly
//   references kernel objects — all interaction is by name through the
//   SharedMemoryLayout.h constants.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <memory>

#include "obs_virtual_mic/AudioFrame.h"
#include "obs_virtual_mic/Logger.h"
#include "obs_virtual_mic/Result.h"
#include "obs_virtual_mic/SharedMemoryLayout.h"

namespace obs_virtual_mic
{

class SharedMemoryManager
{
public:
    explicit SharedMemoryManager(LoggerPtr logger = make_null_logger());
    ~SharedMemoryManager();

    // Non-copyable, non-movable. Owns OS handles.
    SharedMemoryManager(const SharedMemoryManager&)            = delete;
    SharedMemoryManager& operator=(const SharedMemoryManager&) = delete;
    SharedMemoryManager(SharedMemoryManager&&)                 = delete;
    SharedMemoryManager& operator=(SharedMemoryManager&&)      = delete;

    // ── Lifecycle ─────────────────────────────────────────────────────────────

    /// Creates the named MMF and data-ready event. Writes SharedMemoryHeader.
    /// Must be called before write_slot() or data_event().
    /// Returns Result<void>::fail() with Win32 error on failure.
    [[nodiscard]] Result<void> create() noexcept;

    /// Releases the MMF mapping and all handles. Safe to call multiple times.
    void close() noexcept;

    [[nodiscard]] bool is_valid() const noexcept;

    // ── Audio slot writer (IpcThread only) ────────────────────────────────────

    /// Copies one AudioFrame into the next available MMF ring buffer slot.
    /// Returns false if the MMF ring buffer is full (driver not consuming).
    /// When false: increments the drop counter in the MMF control block.
    /// Caller (IpcThread) should increment its own diagnostic counter too.
    /// MUST be called from IpcThread only. NOT re-entrant.
    [[nodiscard]] bool write_slot(const AudioFrame& frame) noexcept;

    // ── Event handle (IpcThread signals after write_slot) ────────────────────

    /// Auto-reset event signaled by IpcThread after writing one or more slots.
    /// The driver waits on this event (opened by name from kernel side).
    /// Returns nullptr if not created yet.
    [[nodiscard]] HANDLE data_event() const noexcept;

    // ── Diagnostics (approximate — safe for UI thread reads) ─────────────────

    /// Total frames dropped at the MMF ring buffer level (full, driver slow).
    [[nodiscard]] uint32_t drop_count_approx() const noexcept;

    /// Current MMF ring buffer fill as percentage (0–100).
    [[nodiscard]] uint32_t buffer_fill_pct_approx() const noexcept;

    /// Sets plugin_alive=1 in the control block. Called periodically by IpcThread.
    void update_heartbeat() noexcept;

private:
    [[nodiscard]] SharedMemoryHeader* header() noexcept;
    [[nodiscard]] const SharedMemoryHeader* header() const noexcept;
    [[nodiscard]] RingBufferControl*  control() noexcept;
    [[nodiscard]] const RingBufferControl*  control() const noexcept;
    [[nodiscard]] AudioSlot*          slot(uint32_t idx) noexcept;
    [[nodiscard]] const AudioSlot*          slot(uint32_t idx) const noexcept;

    LoggerPtr logger_;
    HANDLE    mapping_handle_{nullptr};
    void*     view_{nullptr};
    HANDLE    data_event_{nullptr};
};

} // namespace obs_virtual_mic
