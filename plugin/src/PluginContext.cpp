// plugin/src/PluginContext.cpp

#include "PluginContext.h"

#include <cassert>
#include <cstring>
#include <string>

#include "obs_virtual_mic/IpcConstants.h"
#include "obs_virtual_mic/SharedMemoryLayout.h"
#include "obs_virtual_mic/Version.h"

namespace obs_virtual_mic
{

// ── Construction / Destruction ────────────────────────────────────────────────

PluginContext::PluginContext(LoggerPtr logger)
    : logger_{logger ? std::move(logger) : make_null_logger()}
    , spsc_{std::make_unique<Spsc>()}
{
    // Start the reconnect background thread immediately.
    // It enters a wait loop and only attempts connect() when needed.
    reconnect_running_.store(true, std::memory_order_release);
    reconnect_thread_ = std::thread([this] { reconnect_thread_func(); });

    logger_->info("PluginContext: initialized (SPSC capacity="
                  + std::to_string(kSpscCapacity)
                  + ", ~"
                  + std::to_string(kSpscCapacity * sizeof(AudioFrame) / 1024)
                  + " KB)");
}

PluginContext::~PluginContext()
{
    // Stop the reconnect thread first, before disconnect().
    // Otherwise reconnect_thread_func() could call connect() during destruction.
    reconnect_running_.store(false, std::memory_order_release);
    if (reconnect_thread_.joinable()) reconnect_thread_.join();

    disconnect();
    logger_->info("PluginContext: destroyed");
}

// ── Connection management ─────────────────────────────────────────────────────

bool PluginContext::connect() noexcept
{
    std::lock_guard lock{connect_mutex_};

    const ConnectionState current = state();
    if (current == ConnectionState::Connected ||
        current == ConnectionState::Connecting ||
        current == ConnectionState::Error)
    {
        logger_->warn("PluginContext::connect() skipped in state: "
                      + std::string(to_string(current)));
        return current == ConnectionState::Connected;
    }

    set_state(ConnectionState::Connecting);
    logger_->info("PluginContext: connecting...");

    // ── Step 1: Create MMF ────────────────────────────────────────────────────
    auto shm = std::make_unique<SharedMemoryManager>(logger_);
    auto r_shm = shm->create();
    if (!r_shm.success())
    {
        logger_->error("PluginContext: MMF creation failed ("
                       + r_shm.error_message() + ")");
        set_state(ConnectionState::Error); // MMF failure is unrecoverable
        return false;
    }

    // ── Step 2: Open driver device ────────────────────────────────────────────
    auto driver = std::make_unique<DriverChannel>(logger_);
    auto r_dev = driver->open();
    if (!r_dev.success())
    {
        logger_->warn("PluginContext: driver not found ("
                      + r_dev.error_message()
                      + "). Reconnect will retry in "
                      + std::to_string(kReconnectInterval.count()) + "s.");
        // MMF is valid but driver is absent — keep MMF open so driver can
        // find it when it eventually loads (driver opens MMF by name).
        shm_.reset();  // close stale handle if any
        driver_.reset();
        set_state(ConnectionState::DriverNotFound);
        return false;
    }

    // ── Step 3: IOCTL_CONNECT ─────────────────────────────────────────────────
    // MMF must exist *before* this call — driver opens it by name inside.
    shm_.reset();     // replace any stale handle
    shm_ = std::move(shm);

    driver_.reset();
    driver_ = std::move(driver);

    const uint32_t ipc_err = driver_->connect();
    if (ipc_err != kErrSuccess)
    {
        if (ipc_err == kErrVersionMismatch)
        {
            logger_->error("PluginContext: protocol version mismatch — "
                           "please reinstall the OBS Virtual Mic driver.");
            driver_->close(); driver_.reset();
            shm_->close();    shm_.reset();
            set_state(ConnectionState::Error);
            return false;
        }
        // Other errors: driver may not have processed the MMF yet — retry later.
        logger_->warn("PluginContext: IOCTL_CONNECT failed (err="
                      + std::to_string(ipc_err) + "), will retry.");
        driver_->close(); driver_.reset();
        shm_->close();    shm_.reset();
        set_state(ConnectionState::DriverNotFound);
        return false;
    }

    // ── Step 4: Flush stale SPSC frames ──────────────────────────────────────
    // Frames accumulated while disconnected are stale. Drop them rather than
    // forward arbitrary-age audio to the driver.
    flush_spsc();

    // ── Step 5: Start IPC thread ──────────────────────────────────────────────
    ipc_thread_.reset();
    ipc_thread_ = std::make_unique<IpcWorker>(*spsc_, *shm_, logger_);
    ipc_thread_->start();

    set_state(ConnectionState::Connected);
    logger_->info("PluginContext: connected successfully");
    return true;
}

void PluginContext::disconnect() noexcept
{
    std::lock_guard lock{connect_mutex_};

    if (state() == ConnectionState::Disconnected) return;

    set_state(ConnectionState::Disconnecting);
    logger_->info("PluginContext: disconnecting...");
    unregister_raw_audio_callback();

    // Stop IpcThread first — it holds references to spsc_ and *shm_.
    // join() blocks until the thread exits and performs its final drain.
    if (ipc_thread_)
    {
        ipc_thread_->stop();
        ipc_thread_.reset();
    }

    // Send IOCTL_DISCONNECT before closing the device handle.
    if (driver_)
    {
        driver_->disconnect();
        driver_->close();
        driver_.reset();
    }

    // Close MMF last. The driver DPC may be mid-read — it holds its own
    // kernel mapping (ZwMapViewOfSection). Closing our handle is safe;
    // the kernel section object lives until the last reference (driver) drops it.
    if (shm_)
    {
        shm_->close();
        shm_.reset();
    }

    set_state(ConnectionState::Disconnected);
    logger_->info("PluginContext: disconnected");
}

// ── Audio path (OBS audio callback — lock-free) ───────────────────────────────

bool PluginContext::push_audio(
    const obs_audio_data* audio,
    speaker_layout source_speakers,
    float volume) noexcept
{
    // Fast path: not connected. Relaxed load — we don't synchronize any data
    // based on this check. A transiently stale read is benign (drop one frame).
    if (state_.load(std::memory_order_relaxed) != ConnectionState::Connected)
    {
        return true; // not an error — just not active
    }

    if (!audio || !audio->frames) return true;

    audio_format format = AUDIO_FORMAT_FLOAT_PLANAR;
    speaker_layout speakers = source_speakers;

    if (audio_t* obs_audio = obs_get_audio())
    {
        if (const audio_output_info* info = audio_output_get_info(obs_audio))
        {
            format = info->format;
            if (speakers == SPEAKERS_UNKNOWN)
            {
                speakers = info->speakers;
            }
        }
    }

    if (speakers == SPEAKERS_UNKNOWN)
    {
        speakers = SPEAKERS_STEREO;
    }

    const AudioFrame frame = interleave_stereo(audio, format, speakers, volume);

    if (!spsc_->try_push(frame))
    {
        // SPSC full: IpcThread is lagging. Count the drop for diagnostics.
        spsc_drop_count_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    return true;
}

// ── State & diagnostics ───────────────────────────────────────────────────────

bool PluginContext::push_mixed_audio(const audio_data* audio) noexcept
{
    if (state_.load(std::memory_order_relaxed) != ConnectionState::Connected)
    {
        return true;
    }

    if (!audio || !audio->frames) return true;

    const AudioFrame frame = interleave_mixed_stereo(audio);

    if (!spsc_->try_push(frame))
    {
        spsc_drop_count_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    return true;
}

bool PluginContext::push_captured_audio(
    const audio_data* audio,
    speaker_layout source_speakers,
    float volume,
    bool muted) noexcept
{
    if (state_.load(std::memory_order_relaxed) != ConnectionState::Connected)
    {
        return true;
    }

    if (!audio || !audio->frames) return true;

    speaker_layout speakers = source_speakers;
    if (speakers == SPEAKERS_UNKNOWN)
    {
        if (audio_t* obs_audio = obs_get_audio())
        {
            if (const audio_output_info* info = audio_output_get_info(obs_audio))
            {
                speakers = info->speakers;
            }
        }
    }

    if (speakers == SPEAKERS_UNKNOWN)
    {
        speakers = SPEAKERS_STEREO;
    }

    const float applied_volume = muted ? 0.0f : volume;
    const AudioFrame frame = interleave_captured_stereo(audio, speakers, applied_volume);

    if (!spsc_->try_push(frame))
    {
        spsc_drop_count_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    return true;
}

ConnectionState PluginContext::state() const noexcept
{
    return state_.load(std::memory_order_acquire);
}

uint64_t PluginContext::spsc_drop_count() const noexcept
{
    return spsc_drop_count_.load(std::memory_order_relaxed);
}

uint32_t PluginContext::mmf_drop_count() const noexcept
{
    return shm_ ? shm_->drop_count_approx() : 0u;
}

uint64_t PluginContext::frames_forwarded() const noexcept
{
    return ipc_thread_ ? ipc_thread_->frames_forwarded() : 0ull;
}

uint32_t PluginContext::buffer_fill_pct() const noexcept
{
    return shm_ ? shm_->buffer_fill_pct_approx() : 0u;
}

// ── Private helpers ───────────────────────────────────────────────────────────

void PluginContext::set_state(ConnectionState s) noexcept
{
    state_.store(s, std::memory_order_release);
}

void PluginContext::flush_spsc() noexcept
{
    // Drain any stale frames accumulated while disconnected.
    // Called from connect() while holding connect_mutex_ — safe to call pop.
    AudioFrame stale;
    uint32_t   flushed = 0;
    while (spsc_->try_pop(stale)) ++flushed;

    if (flushed > 0)
    {
        logger_->debug("PluginContext: flushed " + std::to_string(flushed)
                       + " stale SPSC frames before connect");
    }
}

void PluginContext::reconnect_thread_func()
{
    while (reconnect_running_.load(std::memory_order_acquire))
    {
        // Sleep first. This also provides the retry interval.
        // Wakeup is approximate — no cancellation event for Phase 3.
        for (int i = 0; i < 50 && reconnect_running_.load(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        // ~5 seconds elapsed (50 × 100ms)

        if (!reconnect_running_.load(std::memory_order_acquire)) break;

        const ConnectionState s = state();
        if (should_retry(s))
        {
            logger_->debug("PluginContext: reconnect attempt...");
            (void)connect(); // acquires connect_mutex_ internally
        }
    }
}

// ── Interleave helper ─────────────────────────────────────────────────────────
//
// Converts OBS audio to interleaved stereo float32:
//   samples = [L0, R0, L1, R1, ...]
//
// Called from the OBS audio callback. Stack-only — no heap, no locks.

void PluginContext::register_raw_audio_callback() noexcept
{
    bool expected = false;
    if (!raw_audio_registered_.compare_exchange_strong(expected, true))
    {
        return;
    }

    audio_convert_info conversion{};
    conversion.samples_per_sec = kSampleRate;
    conversion.format = AUDIO_FORMAT_FLOAT_PLANAR;
    conversion.speakers = SPEAKERS_STEREO;
    conversion.allow_clipping = false;

    obs_add_raw_audio_callback(
        0,
        &conversion,
        &PluginContext::raw_audio_callback,
        this);

    logger_->info("PluginContext: raw OBS mixer track 1 capture enabled");
}

void PluginContext::unregister_raw_audio_callback() noexcept
{
    bool expected = true;
    if (!raw_audio_registered_.compare_exchange_strong(expected, false))
    {
        return;
    }

    obs_remove_raw_audio_callback(
        0,
        &PluginContext::raw_audio_callback,
        this);

    logger_->info("PluginContext: raw OBS mixer capture disabled");
}

void PluginContext::raw_audio_callback(
    void* param,
    size_t mix_idx,
    audio_data* audio) noexcept
{
    (void)mix_idx;

    auto* self = static_cast<PluginContext*>(param);
    if (self)
    {
        (void)self->push_mixed_audio(audio);
    }
}

namespace
{

float read_sample(
    const obs_audio_data* audio,
    audio_format format,
    uint32_t channels,
    uint32_t frame,
    uint32_t channel) noexcept
{
    if (!audio || channels == 0 || channel >= channels)
    {
        return 0.0f;
    }

    const bool planar = is_audio_planar(format);
    const uint8_t* base = planar ? audio->data[channel] : audio->data[0];
    if (!base)
    {
        return 0.0f;
    }

    const uint32_t index = planar ? frame : (frame * channels + channel);

    switch (format)
    {
        case AUDIO_FORMAT_FLOAT:
        case AUDIO_FORMAT_FLOAT_PLANAR:
            return reinterpret_cast<const float*>(base)[index];

        case AUDIO_FORMAT_16BIT:
        case AUDIO_FORMAT_16BIT_PLANAR:
            return static_cast<float>(reinterpret_cast<const int16_t*>(base)[index]) / 32768.0f;

        case AUDIO_FORMAT_32BIT:
        case AUDIO_FORMAT_32BIT_PLANAR:
            return static_cast<float>(reinterpret_cast<const int32_t*>(base)[index]) / 2147483648.0f;

        case AUDIO_FORMAT_U8BIT:
        case AUDIO_FORMAT_U8BIT_PLANAR:
            return (static_cast<float>(base[index]) - 128.0f) / 128.0f;

        case AUDIO_FORMAT_UNKNOWN:
        default:
            return 0.0f;
    }
}

float read_sample(
    const audio_data* audio,
    audio_format format,
    uint32_t channels,
    uint32_t frame,
    uint32_t channel) noexcept
{
    if (!audio || channels == 0 || channel >= channels)
    {
        return 0.0f;
    }

    const bool planar = is_audio_planar(format);
    const uint8_t* base = planar ? audio->data[channel] : audio->data[0];
    if (!base)
    {
        return 0.0f;
    }

    const uint32_t index = planar ? frame : (frame * channels + channel);

    switch (format)
    {
        case AUDIO_FORMAT_FLOAT:
        case AUDIO_FORMAT_FLOAT_PLANAR:
            return reinterpret_cast<const float*>(base)[index];

        case AUDIO_FORMAT_16BIT:
        case AUDIO_FORMAT_16BIT_PLANAR:
            return static_cast<float>(reinterpret_cast<const int16_t*>(base)[index]) / 32768.0f;

        case AUDIO_FORMAT_32BIT:
        case AUDIO_FORMAT_32BIT_PLANAR:
            return static_cast<float>(reinterpret_cast<const int32_t*>(base)[index]) / 2147483648.0f;

        case AUDIO_FORMAT_U8BIT:
        case AUDIO_FORMAT_U8BIT_PLANAR:
            return (static_cast<float>(base[index]) - 128.0f) / 128.0f;

        case AUDIO_FORMAT_UNKNOWN:
        default:
            return 0.0f;
    }
}

float clamp_unit(float sample) noexcept
{
    if (sample > 1.0f) return 1.0f;
    if (sample < -1.0f) return -1.0f;
    return sample;
}

} // namespace

AudioFrame PluginContext::interleave_stereo(
    const obs_audio_data* audio,
    audio_format format,
    speaker_layout speakers,
    float volume) noexcept
{
    AudioFrame frame{};
    frame.protocol_version = kProtocolVersion;
    const uint32_t n = audio->frames > kMaxSamplesPerChannel
        ? kMaxSamplesPerChannel
        : audio->frames;

    frame.sample_count     = n;

    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    frame.timestamp_qpc = static_cast<uint64_t>(qpc.QuadPart);

    uint32_t channels = get_audio_channels(speakers);
    if (channels == 0)
    {
        channels = 2;
    }

    for (uint32_t i = 0; i < n; ++i)
    {
        const float left = read_sample(audio, format, channels, i, 0);
        const float right = channels > 1
            ? read_sample(audio, format, channels, i, 1)
            : left;

        frame.samples[i * 2 + 0] = clamp_unit(left * volume);
        frame.samples[i * 2 + 1] = clamp_unit(right * volume);
    }

    return frame;
}

AudioFrame PluginContext::interleave_mixed_stereo(const audio_data* audio) noexcept
{
    AudioFrame frame{};
    frame.protocol_version = kProtocolVersion;
    const uint32_t n = audio->frames > kMaxSamplesPerChannel
        ? kMaxSamplesPerChannel
        : audio->frames;

    frame.sample_count = n;

    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    frame.timestamp_qpc = static_cast<uint64_t>(qpc.QuadPart);

    for (uint32_t i = 0; i < n; ++i)
    {
        const float left = read_sample(audio, AUDIO_FORMAT_FLOAT_PLANAR, 2, i, 0);
        const float right = read_sample(audio, AUDIO_FORMAT_FLOAT_PLANAR, 2, i, 1);

        frame.samples[i * 2 + 0] = clamp_unit(left);
        frame.samples[i * 2 + 1] = clamp_unit(right);
    }

    return frame;
}

AudioFrame PluginContext::interleave_captured_stereo(
    const audio_data* audio,
    speaker_layout speakers,
    float volume) noexcept
{
    AudioFrame frame{};
    frame.protocol_version = kProtocolVersion;
    const uint32_t n = audio->frames > kMaxSamplesPerChannel
        ? kMaxSamplesPerChannel
        : audio->frames;

    frame.sample_count = n;

    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    frame.timestamp_qpc = static_cast<uint64_t>(qpc.QuadPart);

    uint32_t channels = get_audio_channels(speakers);
    if (channels == 0)
    {
        channels = 2;
    }

    for (uint32_t i = 0; i < n; ++i)
    {
        const float left = read_sample(audio, AUDIO_FORMAT_FLOAT_PLANAR, channels, i, 0);
        const float right = channels > 1
            ? read_sample(audio, AUDIO_FORMAT_FLOAT_PLANAR, channels, i, 1)
            : left;

        frame.samples[i * 2 + 0] = clamp_unit(left * volume);
        frame.samples[i * 2 + 1] = clamp_unit(right * volume);
    }

    return frame;
}

} // namespace obs_virtual_mic
