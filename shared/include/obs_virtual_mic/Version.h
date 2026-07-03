// shared/include/obs_virtual_mic/Version.h
//
// Single source of truth for project version. Consumed by:
//   - CMakeLists.txt (via configure_file)
//   - Plugin metadata (obs_module_ver)
//   - Driver IOCTL handshake (IpcConnectResponse::driver_version)
//   - Installer WiX manifest
//
// Bump PATCH for bugfixes, MINOR for new features (backward compatible),
// MAJOR for breaking protocol changes (requires matching driver + plugin).

#pragma once

#include <cstdint>

namespace obs_virtual_mic
{

inline constexpr uint32_t kVersionMajor = 0;
inline constexpr uint32_t kVersionMinor = 1;
inline constexpr uint32_t kVersionPatch = 0;

/// Packed version: major<<16 | minor<<8 | patch. Used in IOCTL handshake.
inline constexpr uint32_t kVersionPacked =
    (kVersionMajor << 16) | (kVersionMinor << 8) | kVersionPatch;

inline constexpr char kVersionString[] = "0.1.0";
inline constexpr char kProjectName[]   = "OBS Virtual Mic";

} // namespace obs_virtual_mic
