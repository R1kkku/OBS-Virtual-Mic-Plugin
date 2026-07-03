// shared/include/obs_virtual_mic/Logger.h
//
// Logging interface for the IPC layer.
//
// Design:
//   - ILogger is an abstract interface. The plugin provides an OBS-backed
//     implementation (blog_* calls). Tests and standalone IPC layer use NullLogger.
//   - Virtual dispatch on ILogger is intentional and acceptable — logging is
//     never on the real-time audio callback path.
//   - std::string_view for message: no allocation at the call site. The logger
//     implementation may choose to allocate (e.g., for buffering).
//   - Thread-safe: implementations must be safe to call from IpcThread and
//     UI thread concurrently. The plugin OBS logger is already thread-safe.
//
// Usage:
//   auto logger = std::make_shared<NullLogger>();
//   logger->write(LogLevel::Info, "IPC connected");
//
//   // Format a message (helper):
//   log_fmt(*logger, LogLevel::Warning, "drop_count={}", count);

#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace obs_virtual_mic
{

enum class LogLevel : uint8_t
{
    Debug   = 0,
    Info    = 1,
    Warning = 2,
    Error   = 3,
};

/// Abstract logging interface. Implement once per host (OBS plugin, test, CLI tool).
class ILogger
{
public:
    virtual ~ILogger() = default;

    /// Write a log message. Must be thread-safe. Must not throw.
    virtual void write(LogLevel level, std::string_view message) noexcept = 0;

    // Convenience overloads
    void debug(std::string_view msg) noexcept { write(LogLevel::Debug, msg); }
    void info(std::string_view msg)  noexcept { write(LogLevel::Info,  msg); }
    void warn(std::string_view msg)  noexcept { write(LogLevel::Warning, msg); }
    void error(std::string_view msg) noexcept { write(LogLevel::Error, msg); }
};

/// No-op logger. Default for tests and components without a host logger.
class NullLogger final : public ILogger
{
public:
    void write(LogLevel, std::string_view) noexcept override {}
};

/// Logger that writes to stderr. Useful for standalone tools and driver tests.
class StderrLogger final : public ILogger
{
public:
    void write(LogLevel level, std::string_view message) noexcept override
    {
        const char* prefix = "[ DBG]";
        switch (level)
        {
            case LogLevel::Info:    prefix = "[INFO]"; break;
            case LogLevel::Warning: prefix = "[ WRN]"; break;
            case LogLevel::Error:   prefix = "[ ERR]"; break;
            default: break;
        }
        // fprintf is thread-safe (CRT mutex) on MSVC
        std::fprintf(stderr, "OBSVirtualMic %s %.*s\n",
            prefix,
            static_cast<int>(message.size()), message.data());
    }
};

/// Shared logger type alias used throughout the IPC layer.
using LoggerPtr = std::shared_ptr<ILogger>;

/// Create a default (null) logger when no logger is provided.
inline LoggerPtr make_null_logger()
{
    return std::make_shared<NullLogger>();
}

} // namespace obs_virtual_mic
