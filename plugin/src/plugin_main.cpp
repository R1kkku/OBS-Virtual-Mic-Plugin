// plugin/src/plugin_main.cpp
//
// OBS module entry points for OBS Virtual Mic.
//
// OBS plugin lifecycle:
//   1. OBS calls obs_module_load() on plugin startup
//   2. obs_module_load() creates PluginContext (global singleton)
//   3. obs_module_load() registers the audio filter type
//   4. User adds "OBS Virtual Mic" filter to a microphone source
//   5. filter_create() is called → connect() fires → IPC channel opens
//   6. filter_audio() is called per audio frame → push_audio() → SPSC
//   7. IpcThread drains SPSC → MMF → signals driver event
//   8. Driver reads MMF → exposes as Windows recording device
//   9. User closes OBS or removes filter → filter_destroy() → disconnect()
//  10. obs_module_unload() destroys PluginContext
//
// Global state:
//   g_context — raw pointer (not smart pointer) because OBS's C API calls
//   obs_module_unload() at a time when global destructors may have already
//   run. Raw pointer with explicit cleanup in obs_module_unload() is safer.

#include <obs/obs-module.h>
#include <obs/obs-frontend-api.h>

#include "AudioFilter.h"
#include "OBSLogger.h"
#ifdef OBSVM_WITH_UI
#include "StatusDock.h"
#endif
#include "PluginContext.h"
#include <obs_virtual_mic/PluginVersion.h>

// ── Module declaration ────────────────────────────────────────────────────────
// OBS_DECLARE_MODULE() generates the obs_module_set_pointer() export and
// related boilerplate required by OBS's plugin loader.
OBS_DECLARE_MODULE()

// Locale support: OBS will look for locale/en-US.ini in the plugin directory.
// For Phase 3 (no strings requiring localization yet), this is a no-op.
OBS_MODULE_USE_DEFAULT_LOCALE("obs-virtual-mic", "en-US")

// ── Global state ──────────────────────────────────────────────────────────────

namespace obs_virtual_mic
{
    PluginContext* g_context = nullptr;
}

// ── Module entry points ───────────────────────────────────────────────────────

MODULE_EXPORT bool obs_module_load()
{
    blog(LOG_INFO,
         "[OBSVirtualMic] Loading version " OBS_VIRTUAL_MIC_VERSION_STRING
         " (protocol v" OBS_VIRTUAL_MIC_PROTOCOL_VERSION_STRING ")");

    // Create the plugin context. Uses OBS logger for all IPC layer messages.
    auto logger = std::make_shared<obs_virtual_mic::OBSLogger>();
    obs_virtual_mic::g_context =
        new (std::nothrow) obs_virtual_mic::PluginContext{std::move(logger)};

    if (!obs_virtual_mic::g_context)
    {
        blog(LOG_ERROR, "[OBSVirtualMic] Failed to allocate PluginContext");
        return false;
    }

    // Register the audio filter type with OBS.
    // OBS stores a copy of the obs_source_info struct, so local lifetime is fine.
    const obs_source_info filter_info = obs_virtual_mic::make_filter_info();
    obs_register_source(&filter_info);

#ifdef OBSVM_WITH_UI
    // Register frontend event callback to add the status dock once the
    // OBS main window is fully constructed (FINISHED_LOADING event).
    // The lambda runs on the Qt main thread — safe to create QWidget here.
    obs_frontend_add_event_callback(
        [](enum obs_frontend_event event, void*)
        {
            if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
            {
                auto* dock = new obs_virtual_mic::StatusDock();
                obs_frontend_add_dock_by_id(
                    "obs_virtual_mic_status",   // unique ID
                    "OBS Virtual Mic",           // dock title
                    dock);
                blog(LOG_INFO, "[OBSVirtualMic] Status dock added");
            }
        },
        nullptr);
#endif

    blog(LOG_INFO, "[OBSVirtualMic] Loaded successfully. "
                   "Add 'OBS Virtual Mic' as a filter on your microphone source.");
    return true;
}

MODULE_EXPORT void obs_module_unload()
{
    blog(LOG_INFO, "[OBSVirtualMic] Unloading...");

    delete obs_virtual_mic::g_context;
    obs_virtual_mic::g_context = nullptr;

    blog(LOG_INFO, "[OBSVirtualMic] Unloaded");
}

// Optional: override module name and description used by OBS's plugin browser.
MODULE_EXPORT const char* obs_module_name()
{
    return "OBS Virtual Mic";
}

MODULE_EXPORT const char* obs_module_description()
{
    return "Exposes OBS processed microphone audio as a native Windows recording device. "
           "No VB-CABLE or VoiceMeeter required.";
}
