// shared/include/obs_virtual_mic/Result.h
//
// Lightweight Result<T> type for operations that can fail with a Win32 error.
// Used by SharedMemoryManager, DriverChannel, and IpcThread to propagate
// errors without exceptions (forbidden on real-time paths) or raw out-params.
//
// Not intended to replace std::expected (C++23). Simple, zero-overhead wrapper
// that forces callers to check success() before accessing value().
//
// Usage:
//   Result<HANDLE> r = open_device();
//   if (!r) { logger->write(LogLevel::Error, r.error_message()); return; }
//   use(r.value());

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

// Windows.h for DWORD / FormatMessage — included only in user-mode contexts.
// If this header is ever needed in kernel mode, replace DWORD with uint32_t
// and remove the FormatMessage call.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace obs_virtual_mic
{

/// Lightweight error-or-value type. T must be default-constructible.
template<typename T>
class Result
{
    static_assert(std::is_default_constructible_v<T>,
        "Result<T>: T must be default-constructible");

public:
    // ── Factories ─────────────────────────────────────────────────────────────

    [[nodiscard]] static Result ok(T value) noexcept(std::is_nothrow_move_constructible_v<T>)
    {
        return Result{std::move(value), ERROR_SUCCESS};
    }

    [[nodiscard]] static Result fail(DWORD win32_error) noexcept
    {
        return Result{T{}, win32_error};
    }

    /// Captures the current GetLastError() value.
    [[nodiscard]] static Result fail_last() noexcept
    {
        return fail(GetLastError());
    }

    // ── Queries ───────────────────────────────────────────────────────────────

    [[nodiscard]] bool success() const noexcept { return error_ == ERROR_SUCCESS; }
    [[nodiscard]] explicit operator bool() const noexcept { return success(); }

    [[nodiscard]] const T& value() const& noexcept { return value_; }
    [[nodiscard]] T&& value() && noexcept { return std::move(value_); }

    [[nodiscard]] DWORD error() const noexcept { return error_; }

    /// Human-readable Win32 error description. Allocates — call from UI thread only.
    [[nodiscard]] std::string error_message() const
    {
        if (success()) return "OK";

        LPSTR buf = nullptr;
        DWORD len = FormatMessageA(
            FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, error_, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
            reinterpret_cast<LPSTR>(&buf), 0, nullptr);

        if (!buf || len == 0) return "Unknown error (" + std::to_string(error_) + ")";

        std::string msg(buf, len);
        LocalFree(buf);
        // Strip trailing \r\n
        while (!msg.empty() && (msg.back() == '\r' || msg.back() == '\n'))
            msg.pop_back();
        return msg;
    }

private:
    Result(T value, DWORD error) noexcept(std::is_nothrow_move_constructible_v<T>)
        : value_{std::move(value)}, error_{error}
    {
    }

    T     value_;
    DWORD error_;
};

/// Specialization for void results (operations that either succeed or fail).
template<>
class Result<void>
{
public:
    [[nodiscard]] static Result ok() noexcept { return Result{ERROR_SUCCESS}; }
    [[nodiscard]] static Result fail(DWORD err) noexcept { return Result{err}; }
    [[nodiscard]] static Result fail_last() noexcept { return fail(GetLastError()); }

    [[nodiscard]] bool success() const noexcept { return error_ == ERROR_SUCCESS; }
    [[nodiscard]] explicit operator bool() const noexcept { return success(); }
    [[nodiscard]] DWORD error() const noexcept { return error_; }

    [[nodiscard]] std::string error_message() const
    {
        Result<int> proxy = success() ? Result<int>::ok(0) : Result<int>::fail(error_);
        return proxy.error_message();
    }

private:
    explicit Result(DWORD error) noexcept : error_{error} {}
    DWORD error_;
};

} // namespace obs_virtual_mic
