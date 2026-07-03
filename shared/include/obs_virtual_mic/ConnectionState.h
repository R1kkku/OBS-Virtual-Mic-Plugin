// shared/include/obs_virtual_mic/ConnectionState.h
//
// Connection state machine for the plugin ↔ driver IPC channel.
//
// State transitions:
//
//   [Disconnected] ──start()──► [Connecting]
//                                    │
//                         ┌──success─┘──failure──┐
//                         ▼                       ▼
//                    [Connected]             [DriverNotFound]
//                         │                       │
//                    driver removed          retry timer
//                         │                       │
//                         ▼                       ▼
//                   [Reconnecting] ◄──────────────┘
//                         │
//                    stop() called
//                         │
//                         ▼
//                  [Disconnecting]
//                         │
//                         ▼
//                   [Disconnected]
//
// [Error] is a terminal state reached when an unrecoverable fault occurs
// (e.g., MMF creation failure due to out-of-memory, protocol version mismatch).
// Requires plugin reload to recover.

#pragma once

#include <cstdint>
#include <string_view>

namespace obs_virtual_mic
{

enum class ConnectionState : uint8_t
{
    Disconnected   = 0, ///< Initial state. No resources held.
    Connecting     = 1, ///< Opening MMF, creating events, sending IOCTL_CONNECT.
    Connected      = 2, ///< Driver acknowledged. Audio flowing.
    Disconnecting  = 3, ///< Graceful shutdown in progress.
    Reconnecting   = 4, ///< Driver lost; waiting before retry.
    DriverNotFound = 5, ///< Driver device (\\.\\OBSVirtualMic) not present. Retry pending.
    Error          = 6, ///< Unrecoverable fault. Requires plugin reload.
};

/// Human-readable name for logging and UI display.
[[nodiscard]] constexpr std::string_view to_string(ConnectionState s) noexcept
{
    switch (s)
    {
        case ConnectionState::Disconnected:   return "Disconnected";
        case ConnectionState::Connecting:     return "Connecting";
        case ConnectionState::Connected:      return "Connected";
        case ConnectionState::Disconnecting:  return "Disconnecting";
        case ConnectionState::Reconnecting:   return "Reconnecting";
        case ConnectionState::DriverNotFound: return "Driver Not Found";
        case ConnectionState::Error:          return "Error";
    }
    return "Unknown";
}

/// Returns true if the given state allows audio frames to be pushed to SPSC.
/// The audio callback checks this to decide whether to discard frames early.
[[nodiscard]] constexpr bool is_audio_active(ConnectionState s) noexcept
{
    return s == ConnectionState::Connected;
}

/// Returns true if a connection attempt should be retried automatically.
[[nodiscard]] constexpr bool should_retry(ConnectionState s) noexcept
{
    return s == ConnectionState::DriverNotFound || s == ConnectionState::Reconnecting;
}

} // namespace obs_virtual_mic
