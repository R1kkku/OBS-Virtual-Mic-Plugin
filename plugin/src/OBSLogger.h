// plugin/src/OBSLogger.h
//
// ILogger implementation backed by OBS's blog() function.
//
// Maps obs_virtual_mic::LogLevel to OBS LOG_* constants.
// Thread-safe: blog() is thread-safe in libobs.
// noexcept: blog() does not throw.
//
// Usage:
//   auto logger = std::make_shared<OBSLogger>();
//   auto shm = SharedMemoryManager{logger};

#pragma once

#include <obs/obs-module.h>

#include "obs_virtual_mic/Logger.h"

namespace obs_virtual_mic
{

class OBSLogger final : public ILogger
{
public:
    void write(LogLevel level, std::string_view message) noexcept override
    {
        int blog_level = LOG_INFO;
        switch (level)
        {
            case LogLevel::Debug:   blog_level = LOG_DEBUG;   break;
            case LogLevel::Warning: blog_level = LOG_WARNING; break;
            case LogLevel::Error:   blog_level = LOG_ERROR;   break;
            case LogLevel::Info:    blog_level = LOG_INFO;    break;
        }

        // blog() expects a null-terminated string.
        // message may not be null-terminated — format via %.*s.
        blog(blog_level, "[OBSVirtualMic] %.*s",
             static_cast<int>(message.size()), message.data());
    }
};

} // namespace obs_virtual_mic
