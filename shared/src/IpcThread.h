// shared/src/IpcThread.h
//
// Dedicated background thread that moves audio from the SPSC ring buffer into
// the shared memory MMF ring buffer and signals the driver.
//
// Design:
//   Template parameters:
//     SpscCapacity — compile-time capacity of the SpscRingBuffer (power of 2).
//     ShmWriter    — type satisfying the ShmWritable concept (see below).
//                    Production: SharedMemoryManager. Tests: mock struct.
//
//   IpcThread is NOT on the real-time audio callback path. It MAY:
//     - Call Windows APIs (SetEvent, WaitForSingleObject)
//     - Allocate memory during init/shutdown (not in the loop itself)
//     - Use std::thread
//
//   The audio callback thread MUST NOT be slowed by IpcThread operation.
//   The SPSC ring buffer is the decoupling mechanism.
//
// Wake strategy:
//   IpcThread uses WaitForSingleObject(shutdown_event_, 1) as its sleep.
//   This gives:
//     - Maximum 1ms additional latency per frame batch (within 10ms budget)
//     - Immediate wakeup on shutdown() via SetEvent(shutdown_event_)
//     - Zero busy-wait CPU usage when SPSC is empty
//
// Heartbeat:
//   Every kHeartbeatIntervalMs iterations, writes plugin_alive=1 to the MMF
//   control block via shm_.update_heartbeat(). The driver detects stale
//   connections when heartbeat is absent for > 2 * kHeartbeatIntervalMs.
//
// Statistics:
//   IpcThread maintains atomic counters for frames forwarded and frames
//   dropped at the SPSC level. The plugin UI reads these for display.
//   Counters never reset — UI computes delta between polls.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <concepts>
#include <cstdint>
#include <thread>

#include "obs_virtual_mic/AudioFrame.h"
#include "obs_virtual_mic/Logger.h"
#include "obs_virtual_mic/SpscRingBuffer.h"

namespace obs_virtual_mic
{

// ── ShmWritable concept ───────────────────────────────────────────────────────
// Any type satisfying this concept can serve as the ShmWriter parameter.
// Enables mocking in tests without virtual dispatch.

template<typename T>
concept ShmWritable = requires(T t, const AudioFrame& f)
{
    { t.write_slot(f) } noexcept -> std::same_as<bool>;
    { t.data_event()  } noexcept -> std::same_as<HANDLE>;
    { t.is_valid()    } noexcept -> std::same_as<bool>;
    { t.update_heartbeat() } noexcept;
};

// ── IpcThread ─────────────────────────────────────────────────────────────────

template<std::size_t SpscCapacity, ShmWritable ShmWriter>
class IpcThread
{
public:
    /// Heartbeat interval: write plugin_alive every N milliseconds.
    static constexpr uint32_t kHeartbeatIntervalMs = 250;

    IpcThread(SpscRingBuffer<AudioFrame, SpscCapacity>& spsc,
              ShmWriter&                                 shm,
              LoggerPtr                                  logger = make_null_logger())
        : spsc_{spsc}
        , shm_{shm}
        , logger_{logger ? std::move(logger) : make_null_logger()}
    {
    }

    ~IpcThread()
    {
        stop();
    }

    // Non-copyable, non-movable. Owns std::thread and HANDLE.
    IpcThread(const IpcThread&)            = delete;
    IpcThread& operator=(const IpcThread&) = delete;
    IpcThread(IpcThread&&)                 = delete;
    IpcThread& operator=(IpcThread&&)      = delete;

    // ── Lifecycle ─────────────────────────────────────────────────────────────

    /// Starts the IPC thread. shm_.is_valid() must be true before calling.
    /// Safe to call only once (until stop() is called).
    void start()
    {
        if (running_.load(std::memory_order_acquire))
        {
            logger_->warn("IpcThread::start() called while already running");
            return;
        }

        shutdown_event_ = CreateEventW(
            nullptr,
            FALSE,   // auto-reset
            FALSE,   // initially unsignaled
            nullptr  // unnamed — internal to this process
        );

        if (!shutdown_event_)
        {
            logger_->error("IpcThread: CreateEvent failed for shutdown_event_");
            return;
        }

        running_.store(true, std::memory_order_release);
        thread_ = std::thread([this] { thread_func(); });
        logger_->info("IpcThread: started");
    }

    /// Signals the thread to stop and blocks until it exits.
    /// Performs a final drain of the SPSC buffer after thread exits.
    void stop()
    {
        if (!running_.load(std::memory_order_acquire)) return;

        running_.store(false, std::memory_order_release);

        if (shutdown_event_)
        {
            SetEvent(shutdown_event_); // wake WaitForSingleObject immediately
        }

        if (thread_.joinable()) thread_.join();

        if (shutdown_event_)
        {
            CloseHandle(shutdown_event_);
            shutdown_event_ = nullptr;
        }

        logger_->info("IpcThread: stopped. frames_forwarded="
                      + std::to_string(frames_forwarded_.load())
                      + " frames_dropped_spsc="
                      + std::to_string(frames_dropped_spsc_.load()));
    }

    [[nodiscard]] bool is_running() const noexcept
    {
        return running_.load(std::memory_order_acquire);
    }

    // ── Diagnostics (safe to read from UI thread) ─────────────────────────────

    /// Total audio frames successfully written to MMF since start().
    [[nodiscard]] uint64_t frames_forwarded() const noexcept
    {
        return frames_forwarded_.load(std::memory_order_relaxed);
    }

    /// Total frames dropped at the SPSC level (callback was faster than IPC thread).
    /// This counter is maintained by the *plugin audio callback*, not by IpcThread.
    /// IpcThread only tracks SPSC-level drops it observes (empty SPSC ≠ drop).
    [[nodiscard]] uint64_t frames_dropped_spsc() const noexcept
    {
        return frames_dropped_spsc_.load(std::memory_order_relaxed);
    }

private:
    void thread_func()
    {
        uint32_t heartbeat_counter = 0;

        while (running_.load(std::memory_order_acquire))
        {
            // ── Drain SPSC → MMF ──────────────────────────────────────────────
            bool wrote_any = false;
            AudioFrame frame;

            while (spsc_.try_pop(frame))
            {
                if (shm_.is_valid())
                {
                    if (shm_.write_slot(frame))
                    {
                        frames_forwarded_.fetch_add(1, std::memory_order_relaxed);
                        wrote_any = true;
                    }
                    else
                    {
                        // MMF ring buffer full (driver not consuming fast enough).
                        frames_dropped_spsc_.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }

            // ── Signal driver after batch write ───────────────────────────────
            if (wrote_any && shm_.is_valid())
            {
                HANDLE ev = shm_.data_event();
                if (ev) SetEvent(ev);
            }

            // ── Heartbeat ─────────────────────────────────────────────────────
            ++heartbeat_counter;
            if (heartbeat_counter >= kHeartbeatIntervalMs)
            {
                heartbeat_counter = 0;
                shm_.update_heartbeat();
            }

            // ── Sleep (wake on shutdown or timeout) ───────────────────────────
            // 1ms max. Gives <1ms additional IPC latency above OBS callback period.
            WaitForSingleObject(shutdown_event_, 1);
        }

        // ── Final drain ───────────────────────────────────────────────────────
        // Ensure no frames are abandoned in the SPSC after stop() is called.
        AudioFrame frame;
        while (spsc_.try_pop(frame))
        {
            if (shm_.is_valid())
            {
                if (shm_.write_slot(frame))
                {
                    frames_forwarded_.fetch_add(1, std::memory_order_relaxed);
                }
                else
                {
                    frames_dropped_spsc_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    }

    // ── Members ───────────────────────────────────────────────────────────────

    SpscRingBuffer<AudioFrame, SpscCapacity>& spsc_;
    ShmWriter&                                shm_;
    LoggerPtr                                 logger_;

    std::atomic<bool>     running_{false};
    std::thread           thread_;
    HANDLE                shutdown_event_{nullptr};

    // Diagnostic counters — written by IpcThread, read by UI thread.
    alignas(64) std::atomic<uint64_t> frames_forwarded_{0};
    alignas(64) std::atomic<uint64_t> frames_dropped_spsc_{0};
};

} // namespace obs_virtual_mic
