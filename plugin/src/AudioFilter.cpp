// plugin/src/AudioFilter.cpp
//
// OBS audio filter implementation.
//
// Global state coupling:
//   AudioFilter.cpp accesses g_context (defined in plugin_main.cpp).
//   This is intentional — the PluginContext is a per-plugin-load singleton.
//   The extern declaration below makes the dependency explicit.

#include "AudioFilter.h"
#include "PluginContext.h"

#include <obs/obs-module.h>
#include <obs/obs-source.h>

#include <atomic>
#include <cstdint>

// ── Global state (owned by plugin_main.cpp) ───────────────────────────────────
// Forward-declared here; defined in plugin_main.cpp.
namespace obs_virtual_mic { extern PluginContext* g_context; }

namespace obs_virtual_mic
{

// ── Per-filter instance ───────────────────────────────────────────────────────
// Each filter instance added by the user to a source gets one of these.
// It holds a back-pointer to the source for identification in logs.

struct FilterInstance
{
    obs_source_t* source{nullptr}; // weak ref — OBS owns the source
    obs_source_t* parent{nullptr};
    bool capture_registered{false};
};

// Reference count: how many filter instances exist right now.
// connect() fires on first instance; disconnect() on last.
static std::atomic<int32_t> g_instance_count{0};

// ── OBS callbacks ─────────────────────────────────────────────────────────────

static const char* filter_get_name(void* /*unused*/)
{
    return "OBS Virtual Mic";
}

static void source_audio_capture(
    void* param,
    obs_source_t* source,
    const audio_data* audio,
    bool muted)
{
    auto* inst = static_cast<FilterInstance*>(param);
    if (!g_context || !inst || !audio) return;

    const speaker_layout speakers = obs_source_get_speaker_layout(source);
    const float volume = obs_source_get_volume(source);

    (void)g_context->push_captured_audio(audio, speakers, volume, muted);
}

static void unregister_source_capture(FilterInstance* inst, obs_source_t* parent)
{
    if (!inst || !inst->capture_registered || !parent) return;

    obs_source_remove_audio_capture_callback(
        parent,
        source_audio_capture,
        inst);
    inst->capture_registered = false;
    inst->parent = nullptr;
}

static void* filter_create(obs_data_t* /*settings*/, obs_source_t* source)
{
    auto* inst = new (std::nothrow) FilterInstance{};
    if (!inst) return nullptr;

    inst->source = source;

    // First instance triggers connection attempt.
    if (g_instance_count.fetch_add(1, std::memory_order_acq_rel) == 0)
    {
        if (g_context)
        {
            blog(LOG_INFO, "[OBSVirtualMic] First filter instance — attempting connect");
            (void)g_context->connect();
        }
    }

    blog(LOG_INFO, "[OBSVirtualMic] Filter created on source '%s'",
         obs_source_get_name(source));

    return inst;
}

static void filter_destroy(void* data)
{
    auto* inst = static_cast<FilterInstance*>(data);
    if (!inst) return;

    blog(LOG_INFO, "[OBSVirtualMic] Filter destroyed on source '%s'",
         obs_source_get_name(inst->source));

    unregister_source_capture(inst, inst->parent);

    // Last instance triggers disconnection.
    if (g_instance_count.fetch_sub(1, std::memory_order_acq_rel) == 1)
    {
        if (g_context)
        {
            blog(LOG_INFO, "[OBSVirtualMic] Last filter instance — disconnecting");
            g_context->disconnect();
        }
    }

    delete inst;
}

static void filter_remove(void* data, obs_source_t* source)
{
    auto* inst = static_cast<FilterInstance*>(data);
    unregister_source_capture(inst, source);
}

static obs_audio_data* filter_audio(void* data, obs_audio_data* audio)
{
    // ── REAL-TIME AUDIO CALLBACK ──────────────────────────────────────────────
    // This function is called from the OBS audio processing thread.
    // It MUST NOT:
    //   - Allocate heap memory
    //   - Lock a mutex
    //   - Call any blocking Windows API
    //   - Access shared memory or the driver directly
    //
    // It MUST:
    //   - Return quickly (< 100µs target)
    //   - Return audio unchanged (pass-through — do not modify samples)
    // ─────────────────────────────────────────────────────────────────────────

    auto* inst = static_cast<FilterInstance*>(data);
    if (inst && !inst->capture_registered)
    {
        obs_source_t* parent = obs_filter_get_parent(inst->source);
        if (parent)
        {
            obs_source_add_audio_capture_callback(
                parent,
                source_audio_capture,
                inst);
            inst->parent = parent;
            inst->capture_registered = true;
            blog(LOG_INFO, "[OBSVirtualMic] Capturing final audio from source '%s'",
                 obs_source_get_name(parent));
        }
    }

    (void)audio;

    return audio; // pass-through: OBS routes audio normally
}

static obs_properties_t* filter_get_properties(void* /*data*/)
{
    // Phase 3: no configurable properties.
    // Phase 5 will add: device name, sample rate selector, status indicator.
    return obs_properties_create();
}

static void filter_get_defaults(obs_data_t* /*settings*/)
{
    // No defaults for v1.0.
}

// ── Factory ───────────────────────────────────────────────────────────────────

obs_source_info make_filter_info() noexcept
{
    obs_source_info info{};

    info.id           = "obs_virtual_mic_filter";
    info.type         = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_AUDIO;

    info.get_name        = filter_get_name;
    info.create          = filter_create;
    info.destroy         = filter_destroy;
    info.filter_remove   = filter_remove;
    info.filter_audio    = filter_audio;
    info.get_properties  = filter_get_properties;
    info.get_defaults    = filter_get_defaults;

    return info;
}

} // namespace obs_virtual_mic
