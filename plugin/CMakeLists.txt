cmake_minimum_required(VERSION 3.28)

# ── Guard ─────────────────────────────────────────────────────────────────────
if(NOT OBS_FOUND)
    message(FATAL_ERROR "plugin/ configured but OBS_FOUND is false — check root CMakeLists")
endif()

# ── Qt6 ───────────────────────────────────────────────────────────────────────
# OBS 31+ is built against Qt6. Make it optional so we can compile core plugin
# without UI if Qt6 is not installed on the compile machine.
find_package(Qt6 COMPONENTS Widgets)

if(Qt6_FOUND)
    # Qt AUTOMOC: processes Q_OBJECT macros in StatusDock.h.
    # Must be set before add_library (affects the target-level property).
    set(CMAKE_AUTOMOC ON)
    set(OBSVM_WITH_UI ON)
else()
    set(OBSVM_WITH_UI OFF)
endif()

# ── Version header ────────────────────────────────────────────────────────────
# Reads kProtocolVersion from shared/include/obs_virtual_mic/SharedMemoryLayout.h at
# configure time so plugin_main.cpp can log it without a C++ include.
file(STRINGS
    "${CMAKE_SOURCE_DIR}/shared/include/obs_virtual_mic/SharedMemoryLayout.h"
    _proto_line
    REGEX "kProtocolVersion = ([0-9]+)")
if(_proto_line MATCHES "kProtocolVersion = ([0-9]+)")
    set(OBS_VIRTUAL_MIC_PROTOCOL_VERSION "${CMAKE_MATCH_1}")
else()
    set(OBS_VIRTUAL_MIC_PROTOCOL_VERSION "?")
    message(WARNING "plugin: could not extract kProtocolVersion from SharedMemoryLayout.h")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/include/obs_virtual_mic/PluginVersion.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/include/obs_virtual_mic/PluginVersion.h"
    @ONLY
)

# ── OBS Plugin target ─────────────────────────────────────────────────────────
# MODULE: loaded by OBS via LoadLibrary (Windows) — not linked directly.
# Name must match what OBS expects: obs-virtual-mic.dll

set(PLUGIN_SOURCES
    src/plugin_main.cpp
    src/AudioFilter.cpp
    src/PluginContext.cpp
)
if(OBSVM_WITH_UI)
    list(APPEND PLUGIN_SOURCES src/StatusDock.cpp)
endif()

add_library(obs-virtual-mic MODULE ${PLUGIN_SOURCES})

set_target_properties(obs-virtual-mic PROPERTIES
    OUTPUT_NAME    "obs-virtual-mic"
    SUFFIX         ".dll"
    # PDB output alongside .dll for symbol server / crash dump analysis
    PDB_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
)

target_include_directories(obs-virtual-mic
    PRIVATE
        # Generated PluginVersion.h
        "${CMAKE_CURRENT_BINARY_DIR}/include"
        # Plugin-private headers (OBSLogger, AudioFilter, PluginContext)
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(obs-virtual-mic
    PRIVATE
        OBSVirtualMic::ipc   # SharedMemoryManager, DriverChannel + shared headers
        OBS::libobs          # Core OBS API (obs_source_info, blog, etc.)
)

if(OBSVM_WITH_UI)
    target_link_libraries(obs-virtual-mic
        PRIVATE
            OBS::frontend        # obs_frontend_add_dock_by_id, obs_frontend_add_event_callback
            Qt6::Widgets         # QWidget, QLabel, QPushButton, QTimer, layouts
    )
    target_compile_definitions(obs-virtual-mic PRIVATE OBSVM_WITH_UI)
endif()


# ── Windows-specific settings ─────────────────────────────────────────────────
if(MSVC)
    # /MP: parallel compilation (speeds up build)
    target_compile_options(obs-virtual-mic PRIVATE /MP)

    # Generate full PDB for release builds (for symbol server)
    target_compile_options(obs-virtual-mic PRIVATE
        $<$<CONFIG:Release>:/Zi>
        $<$<CONFIG:RelWithDebInfo>:/Zi>
    )
    target_link_options(obs-virtual-mic PRIVATE
        $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>
        $<$<CONFIG:RelWithDebInfo>:/DEBUG /OPT:REF /OPT:ICF>
    )
endif()

# ── Dev convenience: copy plugin to OBS plugins directory ─────────────────────
# Set OBS_PLUGIN_INSTALL_DIR to your OBS plugins path to auto-deploy on build.
# Example: -DOBS_PLUGIN_INSTALL_DIR="C:/Program Files/obs-studio/obs-plugins/64bit"
if(OBS_PLUGIN_INSTALL_DIR)
    add_custom_command(TARGET obs-virtual-mic POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:obs-virtual-mic>"
            "${OBS_PLUGIN_INSTALL_DIR}/obs-virtual-mic.dll"
        COMMENT "Deploying obs-virtual-mic.dll → ${OBS_PLUGIN_INSTALL_DIR}"
    )
    message(STATUS "plugin: auto-deploy enabled → ${OBS_PLUGIN_INSTALL_DIR}")
endif()

message(STATUS "plugin: obs-virtual-mic MODULE configured (version=${PROJECT_VERSION}, protocol=${OBS_VIRTUAL_MIC_PROTOCOL_VERSION})")
