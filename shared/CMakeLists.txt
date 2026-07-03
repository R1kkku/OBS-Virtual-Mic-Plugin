cmake_minimum_required(VERSION 3.28)

# ── Phase 1: Header-only INTERFACE target ────────────────────────────────────
# Used by: driver (kernel mode — includes headers directly, never links this target)
#          obs-virtual-mic-ipc (see below)
#          obs-virtual-mic-shared-tests

add_library(obs-virtual-mic-shared INTERFACE)
add_library(OBSVirtualMic::shared ALIAS obs-virtual-mic-shared)

target_include_directories(obs-virtual-mic-shared
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(obs-virtual-mic-shared INTERFACE cxx_std_20)

if(MSVC)
    target_compile_options(obs-virtual-mic-shared INTERFACE
        /W4
        /WX
        /permissive-
        /Zc:__cplusplus
        /Zc:preprocessor
        /utf-8
        /wd4324   # expected: structure padded due to alignas()
    )
    target_compile_definitions(obs-virtual-mic-shared INTERFACE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00  # Windows 10+
    )
endif()

# ── Phase 2: User-mode IPC static library ────────────────────────────────────
# Contains: SharedMemoryManager, DriverChannel (user-mode Win32 only)
# IpcThread is header-only (template) — compiled into each consumer.
#
# NOT linked by the driver (driver uses WDK toolchain, different world).
# Linked by: plugin, installer, tests.

add_library(obs-virtual-mic-ipc STATIC
    src/SharedMemoryManager.cpp
    src/DriverChannel.cpp
)
add_library(OBSVirtualMic::ipc ALIAS obs-virtual-mic-ipc)

target_include_directories(obs-virtual-mic-ipc
    PUBLIC
        # Public: plugin/tests include src/ headers (SharedMemoryManager.h etc.)
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<INSTALL_INTERFACE:include/ipc>
)

target_link_libraries(obs-virtual-mic-ipc
    PUBLIC
        OBSVirtualMic::shared  # gets include/obs_virtual_mic/ and compile flags
)

# Additional Windows libs needed by SharedMemoryManager and DriverChannel.
# These are already available on Windows — no separate find_package needed.
if(WIN32)
    target_link_libraries(obs-virtual-mic-ipc PRIVATE
        kernel32  # CreateFileMapping, MapViewOfFile, CreateEvent, etc.
    )
endif()

# ── Tests ─────────────────────────────────────────────────────────────────────
if(OBS_VIRTUAL_MIC_ENABLE_TESTS)
    add_subdirectory(tests)
endif()
