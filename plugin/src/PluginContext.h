// plugin/src/PluginContext.h
//
// Aggregation root for the OBS Virtual Mic plugin.
//
// PluginContext owns all IPC components and manages their lifecycle:
//
//   SpscRingBuffer   — lives for plugin lifetime; never recreated.
//                      Audio callback pushes here. IpcThread pops here.
//
//   SharedMemoryManager — created on connect(), destroyed on disconnect().
//                         Creates the named MMF the driver maps.
//
//   DriverChannel    — created on connect(), destroyed on disconnect().
//                      Opens \\.\OBSVirtualMic and sends IOCTL_CONNECT.
//
//   IpcThread        — started on connect(), stopped on disconnect().
//                      1ms poll loop: SPSC → MMF → signal driver event.
//
//   ReconnectThread  — background thread polling state every 5 seconds.
//                      Calls connect() automatically when DriverNotFound.
//
// Lifetime guarantees:
//   - SpscRingBuffer pointer is never invalidated while PluginContext lives.
//     IpcThread holds a reference to it; safe even during disconnect/reconnect.
//   - disconnect() first stops IpcThread, then destroys SharedMemoryManager
//     and DriverChannel. Destruction order is the reverse of construction.
//   - push_audio() is safe to call at any ConnectionState. If not Connected,
//     it early-returns. If the SPSC is full it increments drop_count_.
//
// Threading:
//   connect() / disconnect() — called from OBS module load/unload thread,
//                               or from reconnect thread. Protected by connect_mutex_.
//   push_audio()             — called from OBS audio callback. Lock-free. No mutex.
//   state() / statistics     — called from UI thread (Phase 5). Atomic reads.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

// OBS headers
#include <obs/obs.h>
#include <obs/media-io/audio-io.h>

// Shared IPC layer
#include "obs_virtual_mic/AudioFrame.h"
#include "obs_virtual_mic/ConnectionState.h"
#include "obs_virtual_mic/Logger.h"
#include "obs_virtual_mic/SpscRingBuffer.h"
#include "DriverChannel.h"
#include "IpcThread.h"
#include "SharedMemoryManager.h"

namespace obs_virtual_mic
{

class PluginContext
{
public:
    /// SPSC capacity: 64 slots × 8208 bytes = ~512 KB.
    /// At 48kHz/1024 frames per callback: ~1.3 seconds of headroom.
    static constexpr std::size_t kSpscCapacity = 8;

    using Spsc      = SpscRingBuffer<AudioFrame, kSpscCapacity>;
    using IpcWorker = IpcThread<kSpscCapacity, SharedMemoryManager>;

    /// Reconnect retry interval. Background thread waits this long between
    /// connection attempts when the driver is not found.
    static constexpr std::chrono::seconds kReconnectInterval{5};

    explicit PluginContext(LoggerPtr logger);
    ~PluginContext();

    // Non-copyable, non-movable. Owns threads and OS handles.
    PluginContext(const PluginContext&)            = delete;
    PluginContext& operator=(const PluginContext&) = delete;
    PluginContext(PluginContext&&)                 = delete;
    PluginContext& operator=(PluginContext&&)      = delete;

    // ── Connection management ─────────────────────────────────────────────────

    /// Attempt to establish the full IPC connection:
    ///   1. Create MMF (SharedMemoryManager::create)
    ///   2. Open driver device (DriverChannel::open)
    ///   3. IOCTL_CONNECT (DriverChannel::connect)
    ///   4. Flush stale SPSC frames
    ///   5. Start IpcThread
    ///
    /// Returns true on success. On failure, state transitions to
    /// DriverNotFound (driver not installed) or Error (unrecoverable).
    /// Thread-safe: protected by connect_mutex_.
    [[nodiscard]] bool connect() noexcept;

    /// Tear down the IPC connection gracefully:
    ///   1. Stop IpcThread (joins the thread, performs final drain)
    ///   2. IOCTL_DISCONNECT
    ///   3. Close driver device
    ///   4. Close MMF
    ///
    /// Thread-safe: protected by connect_mutex_.
    void disconnect() noexcept;

    // ── Audio path (OBS audio callback — lock-free) ───────────────────────────

    /// Interleave OBS planar audio and push to the SPSC ring buffer.
    /// Called from the OBS audio callback thread. Must not block.
    /// Returns false if the frame was dropped (SPSC full or not connected).
    [[nodiscard]] bool push_audio(
        const obs_audio_data* audio,
        speaker_layout source_speakers,
        float volume = 1.0f) noexcept;

    [[nodiscard]] bool push_mixed_audio(const audio_data* audio) noexcept;

    [[nodiscard]] bool push_captured_audio(
        const audio_data* audio,
        speaker_layout source_speakers,
        float volume,
        bool muted) noexcept;

    // ── State & diagnostics (safe from UI thread) ─────────────────────────────

    [[nodiscard]] ConnectionState state() const noexcept;

    /// Frames dropped at SPSC (audio callback was faster than IpcThread).
    [[nodiscard]] uint64_t spsc_drop_count() const noexcept;

    /// Frames dropped at MMF ring buffer (driver not consuming fast enough).
    [[nodiscard]] uint32_t mmf_drop_count() const noexcept;

    /// Total frames forwarded from SPSC → MMF since last connect().
    [[nodiscard]] uint64_t frames_forwarded() const noexcept;

    /// Approximate MMF ring buffer fill level (0–100%).
    [[nodiscard]] uint32_t buffer_fill_pct() const noexcept;

private:
    void set_state(ConnectionState s) noexcept;
    void flush_spsc() noexcept;
    void reconnect_thread_func();
    void register_raw_audio_callback() noexcept;
    void unregister_raw_audio_callback() noexcept;
    static void raw_audio_callback(
        void* param,
        size_t mix_idx,
        audio_data* audio) noexcept;

    // ── Interleave helper (static — hot path, no virtual) ────────────────────
    [[nodiscard]] static AudioFrame interleave_stereo(
        const obs_audio_data* audio,
        audio_format format,
        speaker_layout speakers,
        float volume) noexcept;
    [[nodiscard]] static AudioFrame interleave_mixed_stereo(
        const audio_data* audio) noexcept;
    [[nodiscard]] static AudioFrame interleave_captured_stereo(
        const audio_data* audio,
        speaker_layout speakers,
        float volume) noexcept;

    // ── Members ───────────────────────────────────────────────────────────────

    LoggerPtr logger_;

    // SPSC: created in constructor, lives for plugin lifetime.
    std::unique_ptr<Spsc> spsc_;

    // IPC components: created on connect(), destroyed on disconnect().
    std::unique_ptr<SharedMemoryManager> shm_;
    std::unique_ptr<DriverChannel>       driver_;
    std::unique_ptr<IpcWorker>           ipc_thread_;

    // Connection state: written by connect/disconnect threads, read by audio
    // callback (relaxed) and UI thread (acquire).
    std::atomic<ConnectionState> state_{ConnectionState::Disconnected};

    // Drop counter: written by audio callback (relaxed), read by UI thread.
    alignas(64) std::atomic<uint64_t> spsc_drop_count_{0};

    std::atomic<bool> raw_audio_registered_{false};

    // Mutex: serializes connect() / disconnect() calls.
    // NOT held during push_audio() — that must remain lock-free.
    std::mutex connect_mutex_;

    // Reconnect background thread.
    std::atomic<bool> reconnect_running_{false};
    std::thread       reconnect_thread_;
};

} // namespace obs_virtual_mic
