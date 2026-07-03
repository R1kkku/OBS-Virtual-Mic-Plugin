// shared/include/obs_virtual_mic/IpcConstants.h
//
// IOCTL codes and constants for plugin ↔ driver communication.
// Both the plugin (user mode) and driver (kernel mode) include this header.
//
// IOCTL design:
//   The plugin sends an IOCTL_OBVM_CONNECT control code to the driver after
//   creating the MMF and event. The driver:
//     1. Opens the MMF by name (ZwOpenSection)
//     2. Maps the MMF into kernel virtual address space
//     3. Opens the data-ready event (ZwOpenEvent)
//     4. Validates SharedMemoryHeader magic + protocol version
//     5. Returns STATUS_SUCCESS or an error code
//
//   No audio data flows through IOCTL — only the connection handshake.
//   All audio data flows through the MMF ring buffer.
//
// Device symbolic link: \\\\.\\OBSVirtualMic
//   Plugin uses CreateFile to get a handle, then DeviceIoControl.

#pragma once

#include <cstdint>

// CTL_CODE is defined in <winioctl.h> (user) and <wdm.h> (kernel).
// We cannot include either here because this header must be neutral.
// Define CTL_CODE locally if not already defined.
#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0
#endif

#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS 0
#endif

namespace obs_virtual_mic
{

/// Windows device type — must be in range 0x8000–0xFFFF for third-party drivers.
inline constexpr uint32_t kDeviceType = 0x8CCD; // arbitrary unique value

/// Device name (kernel) and symbolic link (user mode).
inline constexpr wchar_t kDeviceName[]     = L"\\Device\\OBSVirtualMic";
inline constexpr wchar_t kDeviceSymLink[]  = L"\\DosDevices\\OBSVirtualMic";
inline constexpr wchar_t kDeviceUserPath[] = L"\\\\.\\OBSVirtualMic";

// ── IOCTL function codes ──────────────────────────────────────────────────────
// Allocated in range 0x800–0x8FF (third-party). System uses 0x000–0x7FF.

/// Connect: plugin → driver.
/// Input:  none (MMF and event are opened by name from SharedMemoryLayout.h)
/// Output: IpcConnectResponse
inline constexpr uint32_t kIoctlConnect = CTL_CODE(
    kDeviceType, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS);

/// Disconnect: plugin → driver. Graceful shutdown.
/// Input:  none
/// Output: none
inline constexpr uint32_t kIoctlDisconnect = CTL_CODE(
    kDeviceType, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS);

/// GetStatus: plugin polls driver status.
/// Input:  none
/// Output: IpcStatusResponse
inline constexpr uint32_t kIoctlGetStatus = CTL_CODE(
    kDeviceType, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS);

// ── IOCTL response structures ─────────────────────────────────────────────────

#pragma pack(push, 1)

/// Response to kIoctlConnect.
struct IpcConnectResponse
{
    uint32_t status;           ///< 0 = success; non-zero = NTSTATUS-derived error.
    uint32_t protocol_version; ///< Driver's protocol version; plugin validates.
    uint32_t driver_version;   ///< Driver build version (major<<16 | minor).
    uint32_t reserved;
};

/// Response to kIoctlGetStatus.
struct IpcStatusResponse
{
    uint32_t connected;        ///< 1 if driver has an active MMF mapping.
    uint32_t frames_received;  ///< Total frames read from MMF since connect.
    uint32_t frames_dropped;   ///< Frames dropped due to underrun.
    uint32_t buffer_fill_pct;  ///< Current MMF ring buffer fill percentage (0–100).
    uint64_t last_frame_qpc;   ///< QPC of last successfully consumed frame.
    uint64_t latency_ticks;    ///< Measured latency in QPC ticks (last frame).
};

#pragma pack(pop)

// ── Error codes ───────────────────────────────────────────────────────────────
// Returned in IpcConnectResponse::status when connect fails.

inline constexpr uint32_t kErrSuccess           = 0;
inline constexpr uint32_t kErrVersionMismatch   = 1; // protocol_version mismatch
inline constexpr uint32_t kErrBadMagic          = 2; // SharedMemoryHeader magic wrong
inline constexpr uint32_t kErrMmfOpenFailed     = 3; // driver could not open MMF
inline constexpr uint32_t kErrEventOpenFailed   = 4; // driver could not open event
inline constexpr uint32_t kErrAlreadyConnected  = 5; // driver already has a client
inline constexpr uint32_t kErrInvalidFormat     = 6; // unsupported audio format in header

} // namespace obs_virtual_mic
