// shared/src/DriverChannel.h
//
// User-mode driver communication channel.
//
// Responsibilities:
//   - Open the driver device: CreateFile(\\.\OBSVirtualMic)
//   - Send IOCTL_OBVM_CONNECT after SharedMemoryManager::create() completes
//   - Send IOCTL_OBVM_DISCONNECT on clean shutdown
//   - Poll IOCTL_OBVM_GET_STATUS for diagnostics (IpcThread periodic call)
//   - Handle device-not-found gracefully (driver not installed → DriverNotFound state)
//
// Threading:
//   - open(), close(), connect(), disconnect(): called from IPC thread during
//     state transitions. NOT called concurrently.
//   - get_status(): called from IPC thread on a timer. NOT called concurrently
//     with connect()/disconnect().
//
// Error handling:
//   - connect() returns kErrSuccess (0) or a kErr* constant from IpcConstants.h
//   - open() returns Result<void> with Win32 error — caller maps to ConnectionState
//   - All methods tolerate is_open()==false gracefully (return error, no crash).

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>

#include "obs_virtual_mic/IpcConstants.h"
#include "obs_virtual_mic/Logger.h"
#include "obs_virtual_mic/Result.h"

namespace obs_virtual_mic
{

class DriverChannel
{
public:
    explicit DriverChannel(LoggerPtr logger = make_null_logger());
    ~DriverChannel();

    // Non-copyable, non-movable. Owns device HANDLE.
    DriverChannel(const DriverChannel&)            = delete;
    DriverChannel& operator=(const DriverChannel&) = delete;
    DriverChannel(DriverChannel&&)                 = delete;
    DriverChannel& operator=(DriverChannel&&)      = delete;

    // ── Lifecycle ─────────────────────────────────────────────────────────────

    /// Opens the driver device \\\\.\\OBSVirtualMic.
    /// Returns fail(ERROR_FILE_NOT_FOUND) if the driver is not installed/running.
    [[nodiscard]] Result<void> open() noexcept;

    /// Closes the device handle. Safe to call even if not open.
    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept;

    // ── IOCTL wrappers ────────────────────────────────────────────────────────

    /// Sends IOCTL_OBVM_CONNECT. The driver opens the MMF and event by name.
    /// Returns kErrSuccess on success, or a kErr* constant on failure.
    /// Precondition: SharedMemoryManager::create() has already been called
    /// so the named objects exist before the driver tries to open them.
    [[nodiscard]] uint32_t connect() noexcept;

    /// Sends IOCTL_OBVM_DISCONNECT. Graceful — driver stops reading the MMF.
    void disconnect() noexcept;

    /// Polls driver status. Returns false if IOCTL fails (driver gone).
    [[nodiscard]] bool get_status(IpcStatusResponse& out) noexcept;

private:
    LoggerPtr logger_;
    HANDLE    device_{INVALID_HANDLE_VALUE};
};

} // namespace obs_virtual_mic
