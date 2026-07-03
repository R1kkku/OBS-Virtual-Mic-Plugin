// plugin/src/AudioFilter.h
//
// OBS audio filter definition for OBS Virtual Mic.
//
// Filter type: OBS_SOURCE_TYPE_FILTER | OBS_SOURCE_AUDIO
// Pass-through: filter_audio returns obs_audio_data* unchanged.
//               OBS continues routing audio normally (recording, streaming,
//               monitoring all work). We only observe and forward.
//
// Filter ID:     "obs_virtual_mic_filter"
// Filter name:   "OBS Virtual Mic" (shown in OBS filter list)
//
// Filter lifecycle:
//   create()       — allocates FilterInstance, links to global PluginContext
//   destroy()      — releases FilterInstance, unlinks from PluginContext
//   filter_audio() — HOT PATH: interleave + SPSC push via PluginContext
//   get_defaults() — no settings for v1.0
//   get_properties()— empty properties (v1.0; Phase 5 adds UI controls)
//
// Multiple instances:
//   Reference-counted via g_instance_count. The first instance activates the
//   driver connection; the last to be destroyed deactivates it. All instances
//   push audio to the same global PluginContext SPSC buffer.

#pragma once

#include <obs/obs.h>

namespace obs_virtual_mic
{

/// Returns the obs_source_info for the audio filter.
/// Called once by obs_module_load() to register the filter type.
[[nodiscard]] obs_source_info make_filter_info() noexcept;

} // namespace obs_virtual_mic
