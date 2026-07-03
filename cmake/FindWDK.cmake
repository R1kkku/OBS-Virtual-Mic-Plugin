# cmake/FindWDK.cmake
# Locates the Windows Driver Kit (WDK) installation.
#
# Searches registry (preferred) then common install paths.
# Sets up kernel-mode compiler/linker flags for driver targets.
#
# Imported targets:
#   WDK::Wdm        — ntoskrnl.exe import lib + wdm.h
#   WDK::Ks         — ks.lib (Kernel Streaming, required for AVStream)
#   WDK::Ksmedia    — ksmedia.h (audio-specific KS GUIDs)
#   WDK::Portcls    — portcls.lib (not used directly; kept for completeness)
#
# Output variables:
#   WDK_FOUND             — TRUE if WDK located
#   WDK_ROOT              — WDK installation root
#   WDK_VERSION           — e.g. "10.0.26100.0"
#   WDK_INCLUDE_DIRS      — list of WDK include paths
#   WDK_LIBRARY_DIR       — WDK lib\<ver>\x64 path
#
# Usage:
#   find_package(WDK REQUIRED)
#   target_link_libraries(my_driver PRIVATE WDK::Wdm WDK::Ks WDK::Ksmedia)
#   obs_virtual_mic_apply_driver_flags(my_driver)

cmake_minimum_required(VERSION 3.28)

# ── Registry search ───────────────────────────────────────────────────────────
# WDK installs its root under HKLM\SOFTWARE\Microsoft\Windows Kits\Installed Roots
# Value name: KitsRoot10
if(NOT WDK_ROOT)
    if(CMAKE_HOST_WIN32)
        cmake_host_system_information(RESULT _reg_wdk
            QUERY WINDOWS_REGISTRY
            "HKLM/SOFTWARE/Microsoft/Windows Kits/Installed Roots"
            VALUE "KitsRoot10"
            ERROR_VARIABLE _reg_err
        )
        if(NOT _reg_err AND _reg_wdk)
            set(WDK_ROOT "${_reg_wdk}" CACHE PATH "WDK installation root")
        endif()

        # 32-bit registry node on 64-bit host
        if(NOT WDK_ROOT)
            cmake_host_system_information(RESULT _reg_wdk32
                QUERY WINDOWS_REGISTRY
                "HKLM/SOFTWARE/WOW6432Node/Microsoft/Windows Kits/Installed Roots"
                VALUE "KitsRoot10"
                ERROR_VARIABLE _reg_err32
            )
            if(NOT _reg_err32 AND _reg_wdk32)
                set(WDK_ROOT "${_reg_wdk32}" CACHE PATH "WDK installation root")
            endif()
        endif()
    endif()
endif()

# ── Path fallback ─────────────────────────────────────────────────────────────
if(NOT WDK_ROOT)
    set(_wdk_common_roots
        "C:/Program Files (x86)/Windows Kits/10"
        "C:/Program Files/Windows Kits/10"
    )
    foreach(_path IN LISTS _wdk_common_roots)
        if(EXISTS "${_path}/Include")
            set(WDK_ROOT "${_path}" CACHE PATH "WDK installation root")
            break()
        endif()
    endforeach()
endif()

if(NOT WDK_ROOT)
    set(WDK_FOUND FALSE)
    if(WDK_FIND_REQUIRED)
        message(FATAL_ERROR
            "FindWDK: Could not locate the Windows Driver Kit.\n"
            "Install WDK from https://learn.microsoft.com/windows-hardware/drivers/download-the-wdk\n"
            "or set -DWDK_ROOT=<path> on the CMake command line."
        )
    endif()
    return()
endif()

# ── Version discovery ─────────────────────────────────────────────────────────
# Enumerate Include/<version>/km directories; take the highest version.
file(GLOB _wdk_ver_dirs LIST_DIRECTORIES TRUE "${WDK_ROOT}/Include/*/km")
set(_best_ver "0.0.0.0")
set(_best_dir "")
foreach(_d IN LISTS _wdk_ver_dirs)
    get_filename_component(_parent "${_d}" DIRECTORY)
    get_filename_component(_ver "${_parent}" NAME)
    if(_ver VERSION_GREATER _best_ver)
        set(_best_ver "${_ver}")
        set(_best_dir "${_parent}")
    endif()
endforeach()

if(NOT _best_dir)
    message(FATAL_ERROR "FindWDK: No versioned include directories found under ${WDK_ROOT}/Include")
endif()

set(WDK_VERSION "${_best_ver}" CACHE STRING "WDK version" FORCE)
set(WDK_INCLUDE_KM  "${WDK_ROOT}/Include/${WDK_VERSION}/km")
set(WDK_INCLUDE_SHARED "${WDK_ROOT}/Include/${WDK_VERSION}/shared")
set(WDK_INCLUDE_DIRS "${WDK_INCLUDE_KM}" "${WDK_INCLUDE_SHARED}")
set(WDK_LIBRARY_DIR  "${WDK_ROOT}/Lib/${WDK_VERSION}/km/x64")

message(STATUS "FindWDK: root=${WDK_ROOT}  version=${WDK_VERSION}")
message(STATUS "FindWDK: km include=${WDK_INCLUDE_KM}")
message(STATUS "FindWDK: lib=${WDK_LIBRARY_DIR}")

# ── Validate required libs ────────────────────────────────────────────────────
foreach(_lib IN ITEMS wdm ks ksmedia)
    if(NOT EXISTS "${WDK_LIBRARY_DIR}/${_lib}.lib")
        # ksmedia is header-only (no .lib); skip lib check for it
        if(NOT _lib STREQUAL "ksmedia")
            message(FATAL_ERROR
                "FindWDK: Required library ${_lib}.lib not found in ${WDK_LIBRARY_DIR}"
            )
        endif()
    endif()
endforeach()

# ── Imported targets ──────────────────────────────────────────────────────────
if(NOT TARGET WDK::Wdm)
    add_library(WDK::Wdm INTERFACE IMPORTED GLOBAL)
    target_include_directories(WDK::Wdm INTERFACE
        "${WDK_INCLUDE_KM}"
        "${WDK_INCLUDE_SHARED}"
    )
    target_link_libraries(WDK::Wdm INTERFACE
        "${WDK_LIBRARY_DIR}/wdm.lib"
        "${WDK_LIBRARY_DIR}/ntoskrnl.lib"
        "${WDK_LIBRARY_DIR}/hal.lib"
        "${WDK_LIBRARY_DIR}/BufferOverflowK.lib"
    )
    # Kernel mode: no CRT, no default libs
    target_compile_definitions(WDK::Wdm INTERFACE
        _KERNEL_MODE=1
        POOL_NX_OPTIN=1
        _AMD64_
    )
    target_compile_options(WDK::Wdm INTERFACE
        /kernel           # Restrict to kernel-safe constructs
        /GS-              # No buffer security check (kernel handles separately)
        /Gz               # __stdcall default (required for kernel)
        /EHs-             # Disable C++ exceptions in kernel mode
        /EHc-
        /GR-              # Disable RTTI
        /Zl               # Omit default library name
        /W4               # Warning level 4
        /WX               # Warnings as errors
    )
    target_link_options(WDK::Wdm INTERFACE
        /NODEFAULTLIB
        /DRIVER
        /SUBSYSTEM:NATIVE
        /ENTRY:DriverEntry
        /INCREMENTAL:NO
        /MERGE:.rdata=.text
    )
endif()

if(NOT TARGET WDK::Ks)
    add_library(WDK::Ks INTERFACE IMPORTED GLOBAL)
    target_link_libraries(WDK::Ks INTERFACE
        "${WDK_LIBRARY_DIR}/ks.lib"
        "${WDK_LIBRARY_DIR}/ksguid.lib"
    )
endif()

if(NOT TARGET WDK::Ksmedia)
    add_library(WDK::Ksmedia INTERFACE IMPORTED GLOBAL)
    # ksmedia.h is header-only — included via WDK::Wdm include path
    target_link_libraries(WDK::Ksmedia INTERFACE WDK::Ks)
endif()

if(NOT TARGET WDK::Ntstrsafe)
    add_library(WDK::Ntstrsafe INTERFACE IMPORTED GLOBAL)
    target_link_libraries(WDK::Ntstrsafe INTERFACE
        "${WDK_LIBRARY_DIR}/ntstrsafe.lib"
    )
endif()



# ── Helper: apply driver build settings to a target ──────────────────────────
# Usage: obs_virtual_mic_apply_driver_flags(<target>)
#
# Sets the .sys output suffix and wires up kernel-mode compile options
# that cannot be expressed through INTERFACE properties alone (e.g. /kernel
# must appear before /W4 on the command line for some MSVC versions).
function(obs_virtual_mic_apply_driver_flags target)
    set_target_properties(${target} PROPERTIES
        SUFFIX ".sys"
        OUTPUT_NAME "${target}"
    )
    # Enforce /kernel before all other flags
    target_compile_options(${target} BEFORE PRIVATE /kernel)
endfunction()

set(WDK_FOUND TRUE)
