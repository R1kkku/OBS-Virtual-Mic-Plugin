// shared/src/DriverChannel.cpp

#include "DriverChannel.h"

#include "obs_virtual_mic/SharedMemoryLayout.h"
#include <string>

namespace obs_virtual_mic
{

// ── Construction / Destruction ────────────────────────────────────────────────

DriverChannel::DriverChannel(LoggerPtr logger)
    : logger_{logger ? std::move(logger) : make_null_logger()}
{
}

DriverChannel::~DriverChannel()
{
    close();
}

// ── Lifecycle ─────────────────────────────────────────────────────────────────

Result<void> DriverChannel::open() noexcept
{
    if (is_open())
    {
        logger_->warn("DriverChannel::open() called while already open");
        return Result<void>::ok();
    }

    // FILE_FLAG_OVERLAPPED not set — all IOCTLs in this class are synchronous.
    // If future IOCTLs need async, add FILE_FLAG_OVERLAPPED and OVERLAPPED structs.
    device_ = CreateFileW(
        kDeviceUserPath,
        GENERIC_READ | GENERIC_WRITE,
        0,                        // no sharing
        nullptr,                  // default security
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    if (device_ == INVALID_HANDLE_VALUE)
    {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
        {
            logger_->warn("DriverChannel: driver device not found. "
                          "Is the OBS Virtual Mic driver installed and running?");
        }
        else
        {
            logger_->error("DriverChannel: CreateFile failed, error=" + std::to_string(err));
        }
        return Result<void>::fail(err);
    }

    logger_->info("DriverChannel: device opened successfully");
    return Result<void>::ok();
}

void DriverChannel::close() noexcept
{
    if (is_open())
    {
        CloseHandle(device_);
        device_ = INVALID_HANDLE_VALUE;
        logger_->debug("DriverChannel: device closed");
    }
}

bool DriverChannel::is_open() const noexcept
{
    return device_ != INVALID_HANDLE_VALUE;
}

// ── IOCTL wrappers ────────────────────────────────────────────────────────────

uint32_t DriverChannel::connect() noexcept
{
    if (!is_open())
    {
        logger_->error("DriverChannel::connect() called without open device");
        return kErrMmfOpenFailed;
    }

    // No input buffer: driver opens the MMF and event by their well-known names
    // (kSharedMemoryName, kDataEventName) defined in SharedMemoryLayout.h.
    // This avoids passing handles across the IOCTL boundary, which requires
    // special kernel handle duplication machinery.
    IpcConnectResponse resp{};
    DWORD bytes_returned = 0;

    const BOOL ok = DeviceIoControl(
        device_,
        kIoctlConnect,
        nullptr, 0,                     // no input
        &resp, sizeof(resp),            // output: IpcConnectResponse
        &bytes_returned,
        nullptr);                       // synchronous

    if (!ok)
    {
        DWORD err = GetLastError();
        logger_->error("DriverChannel: IOCTL_CONNECT DeviceIoControl failed, "
                       "win32=" + std::to_string(err));
        return kErrMmfOpenFailed;
    }

    if (bytes_returned < sizeof(IpcConnectResponse))
    {
        logger_->error("DriverChannel: IOCTL_CONNECT response too short: "
                       + std::to_string(bytes_returned) + " bytes");
        return kErrMmfOpenFailed;
    }

    if (resp.status != kErrSuccess)
    {
        logger_->error("DriverChannel: driver rejected connect, status="
                       + std::to_string(resp.status));
        return resp.status;
    }

    if (resp.protocol_version != kProtocolVersion)
    {
        logger_->error("DriverChannel: protocol version mismatch. "
                       "Plugin=" + std::to_string(kProtocolVersion)
                       + " Driver=" + std::to_string(resp.protocol_version));
        return kErrVersionMismatch;
    }

    logger_->info("DriverChannel: connected to driver v"
                  + std::to_string(resp.driver_version >> 16) + "."
                  + std::to_string(resp.driver_version & 0xFFFF));
    return kErrSuccess;
}

void DriverChannel::disconnect() noexcept
{
    if (!is_open()) return;

    DWORD bytes_returned = 0;
    DeviceIoControl(device_, kIoctlDisconnect,
                    nullptr, 0, nullptr, 0, &bytes_returned, nullptr);
    // Best-effort — do not check return value on shutdown path.
    logger_->info("DriverChannel: disconnect IOCTL sent");
}

bool DriverChannel::get_status(IpcStatusResponse& out) noexcept
{
    if (!is_open()) return false;

    DWORD bytes_returned = 0;
    const BOOL ok = DeviceIoControl(
        device_,
        kIoctlGetStatus,
        nullptr, 0,
        &out, sizeof(out),
        &bytes_returned,
        nullptr);

    return ok && bytes_returned >= sizeof(IpcStatusResponse);
}

} // namespace obs_virtual_mic
