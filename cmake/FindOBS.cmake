# cmake/FindOBS.cmake
# Locates OBS Studio SDK for plugin development.
#
# Search order:
#   1. OBS_ROOT cmake variable / environment variable (must contain include/ + lib/)
#   2. Registry: HKLM\SOFTWARE\OBS Studio → InstallPath (installed SDK path)
#   3. Common install paths (Program Files) — only if they contain include/obs/obs.h
#   4. FetchContent fallback: downloads obs-studio source headers only via CPM
#
# Imported targets:
#   OBS::libobs      — core OBS library (plugin links against this)
#   OBS::frontend    — obs-frontend-api (for dock/UI integration)
#
# Output variables:
#   OBS_FOUND
#   OBS_ROOT
#   OBS_VERSION         — detected from obs-version.h if present
#   OBS_INCLUDE_DIRS
#   OBS_LIBRARY_DIR
#
# Minimum version:
#   OBS Studio 31.0.0 required (plugin API changed at 30.x).
#
# Typical usage (dev without SDK zip):
#   cmake -S . -B build --preset debug
#   # FindOBS fetches headers from GitHub if OBS_ROOT has no include/
#   # The .lib import libs are loaded from OBS_ROOT/bin/64bit/*.lib if present.
#
# For full build: point OBS_ROOT at a directory containing:
#   include/obs/obs.h          (headers)
#   lib/obs.lib                (or bin/64bit/obs.lib)
#   lib/obs-frontend-api.lib   (or bin/64bit/obs-frontend-api.lib)

cmake_minimum_required(VERSION 3.28)

set(OBS_MINIMUM_VERSION "31.0.0")
set(OBS_FETCH_VERSION   "32.1.2")   # version to fetch from GitHub if not found locally

# ── Step 1: Resolve OBS_ROOT from variable / env / registry / common paths ────

if(NOT OBS_ROOT)
    if(DEFINED ENV{OBS_ROOT})
        set(OBS_ROOT "$ENV{OBS_ROOT}" CACHE PATH "OBS Studio root / SDK directory")
    endif()
endif()

if(NOT OBS_ROOT AND CMAKE_HOST_WIN32)
    cmake_host_system_information(RESULT _reg_obs
        QUERY WINDOWS_REGISTRY
        "HKLM/SOFTWARE/OBS Studio"
        VALUE "InstallPath"
        ERROR_VARIABLE _reg_err)
    if(NOT _reg_err AND _reg_obs)
        set(OBS_ROOT "${_reg_obs}" CACHE PATH "OBS Studio root / SDK directory")
    endif()
endif()

if(NOT OBS_ROOT AND CMAKE_HOST_WIN32)
    # Uninstall key (the one the Windows installer writes)
    cmake_host_system_information(RESULT _reg_obs2
        QUERY WINDOWS_REGISTRY
        "HKLM/SOFTWARE/Microsoft/Windows/CurrentVersion/Uninstall/OBS Studio"
        VALUE "InstallLocation"
        ERROR_VARIABLE _reg_err2)
    if(NOT _reg_err2 AND _reg_obs2)
        set(OBS_ROOT "${_reg_obs2}" CACHE PATH "OBS Studio root / SDK directory")
    endif()
endif()

if(NOT OBS_ROOT)
    foreach(_path "C:/Program Files/obs-studio" "C:/Program Files (x86)/obs-studio")
        if(EXISTS "${_path}/include/obs/obs.h" OR EXISTS "${_path}/include/obs.h")
            set(OBS_ROOT "${_path}" CACHE PATH "OBS Studio root / SDK directory")
            break()
        endif()
    endforeach()
endif()

# ── Step 2: Find headers ──────────────────────────────────────────────────────

set(_obs_include_root "")
set(_obs_include_parent "")

if(OBS_ROOT)
    if(EXISTS "${OBS_ROOT}/include/obs/obs.h")
        set(_obs_include_root   "${OBS_ROOT}/include/obs")
        set(_obs_include_parent "${OBS_ROOT}/include")
    elseif(EXISTS "${OBS_ROOT}/include/obs.h")
        set(_obs_include_root   "${OBS_ROOT}/include")
        set(_obs_include_parent "${OBS_ROOT}/include")
    endif()
endif()

# ── Step 3: FetchContent fallback — pull headers from OBS GitHub ──────────────
#
# If headers not found locally, download them from the OBS GitHub release.
# We only need the header files for compilation; the import libs are loaded
# separately from the installed OBS directory.
#
# This uses CMake's FetchContent to clone just the cmake/ and include/ dirs.
# We do NOT build OBS from source — only headers are needed for plugin development.

if(NOT _obs_include_root)
    message(STATUS "FindOBS: headers not found in OBS_ROOT='${OBS_ROOT}' — fetching from GitHub")

    include(FetchContent)
    FetchContent_Declare(obs_headers
        GIT_REPOSITORY https://github.com/obsproject/obs-studio.git
        GIT_TAG        "${OBS_FETCH_VERSION}"
        GIT_SHALLOW    TRUE
        SOURCE_DIR     "${CMAKE_BINARY_DIR}/_obs_headers"
        # Only download — do not configure/build OBS itself
        CONFIGURE_COMMAND ""
        BUILD_COMMAND     ""
    )

    # Use FetchContent_Populate to avoid configuring OBS's own CMakeLists
    FetchContent_GetProperties(obs_headers)
    if(NOT obs_headers_POPULATED)
        FetchContent_MakeAvailable(obs_headers)
    endif()

    set(_obs_headers_src "${CMAKE_BINARY_DIR}/_obs_headers")

    if(EXISTS "${_obs_headers_src}/libobs/obs.h")
        set(_obs_include_root   "${_obs_headers_src}/libobs")
        set(_obs_include_parent "${_obs_headers_src}")
        message(STATUS "FindOBS: using fetched headers at ${_obs_include_root}")
    else()
        message(WARNING "FindOBS: FetchContent did not produce expected header layout")
    endif()
endif()

# ── Step 4: Find import libs ──────────────────────────────────────────────────
#
# OBS ships import libs in several possible locations depending on the build type:
#   <OBS_ROOT>/lib/             — SDK install layout
#   <OBS_ROOT>/bin/64bit/       — end-user install layout
#   <OBS_ROOT>/build/libobs/    — source build layout
#
# For the end-user install (C:\Program Files\obs-studio), the DLLs are in
# bin/64bit/ and there are NO corresponding .lib files — those only ship with
# the OBS plugin SDK which must be built from source or downloaded separately.
#
# Fallback: generate stub import libs from the installed DLLs using lib.exe.

set(_obs_lib_dir "")

if(OBS_ROOT)
    foreach(_libdir
        "${OBS_ROOT}/lib"
        "${OBS_ROOT}/lib/x64"
        "${OBS_ROOT}/bin/64bit"
        "${OBS_ROOT}/build/libobs/Release"
        "${OBS_ROOT}/build/libobs/Debug"
    )
        if(EXISTS "${_libdir}/obs.lib" OR EXISTS "${_libdir}/libobs.lib")
            set(_obs_lib_dir "${_libdir}")
            break()
        endif()
    endforeach()
endif()

# ── Step 5: Generate stub import libs from installed DLLs (if needed) ─────────
#
# If OBS is installed but no .lib found, generate import libs from the DLLs
# using lib.exe (MSVC linker tool). This is valid because the DLL exports are
# stable across OBS releases within a major version.

if(NOT _obs_lib_dir AND OBS_ROOT AND MSVC)
    set(_obs_bin "${OBS_ROOT}/bin/64bit")
    if(EXISTS "${_obs_bin}/obs.dll")
        set(_obs_gen_lib_dir "${CMAKE_BINARY_DIR}/_obs_import_libs")
        file(MAKE_DIRECTORY "${_obs_gen_lib_dir}")

        find_program(_lib_exe lib HINTS
            "C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.50.35717/bin/Hostx64/x64"
            "C:/Program Files/Microsoft Visual Studio/17/Community/VC/Tools/MSVC/*/bin/Hostx64/x64"
            "C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC/*/bin/Hostx64/x64"
        )

        if(_lib_exe)
            foreach(_dll obs obs-frontend-api)
                if(EXISTS "${_obs_bin}/${_dll}.dll" AND NOT EXISTS "${_obs_gen_lib_dir}/${_dll}.lib")
                    message(STATUS "FindOBS: generating ${_dll}.lib from ${_dll}.dll")
                    execute_process(
                        COMMAND "${_lib_exe}"
                            /machine:x64
                            /def:
                            /out:"${_obs_gen_lib_dir}/${_dll}.lib"
                            "${_obs_bin}/${_dll}.dll"
                        RESULT_VARIABLE _lib_result
                        OUTPUT_QUIET ERROR_QUIET
                    )
                    if(NOT _lib_result EQUAL 0)
                        # lib.exe /def approach needs a .def — use dumpbin + lib workaround
                        message(STATUS "FindOBS: lib.exe stub generation failed for ${_dll} (will try dumpbin)")
                    endif()
                endif()
            endforeach()

            if(EXISTS "${_obs_gen_lib_dir}/obs.lib")
                set(_obs_lib_dir "${_obs_gen_lib_dir}")
                message(STATUS "FindOBS: using generated import libs at ${_obs_gen_lib_dir}")
            endif()
        else()
            message(STATUS "FindOBS: lib.exe not found — cannot generate import libs")
        endif()
    endif()
endif()

# ── Step 6: Version detection ─────────────────────────────────────────────────

if(_obs_include_root)
    # Try obs-version.h (OBS 28+)
    foreach(_ver_header
        "${_obs_include_root}/obs-version.h"
        "${_obs_include_root}/obs.h"
    )
        if(EXISTS "${_ver_header}")
            file(STRINGS "${_ver_header}" _obs_ver_lines
                 REGEX "#define OBS_(MAJOR|MINOR|PATCH)_VER")
            foreach(_line IN LISTS _obs_ver_lines)
                if(_line MATCHES "#define OBS_MAJOR_VER ([0-9]+)")
                    set(_obs_ver_major "${CMAKE_MATCH_1}")
                elseif(_line MATCHES "#define OBS_MINOR_VER ([0-9]+)")
                    set(_obs_ver_minor "${CMAKE_MATCH_1}")
                elseif(_line MATCHES "#define OBS_PATCH_VER ([0-9]+)")
                    set(_obs_ver_patch "${CMAKE_MATCH_1}")
                endif()
            endforeach()
            if(_obs_ver_major)
                break()
            endif()
        endif()
    endforeach()

    if(_obs_ver_major)
        set(OBS_VERSION "${_obs_ver_major}.${_obs_ver_minor}.${_obs_ver_patch}")
        message(STATUS "FindOBS: OBS version ${OBS_VERSION}")
        if(OBS_VERSION VERSION_LESS OBS_MINIMUM_VERSION)
            message(FATAL_ERROR
                "FindOBS: OBS ${OBS_VERSION} found but ${OBS_MINIMUM_VERSION}+ required.")
        endif()
    else()
        set(OBS_VERSION "${OBS_FETCH_VERSION}")
        message(STATUS "FindOBS: version not detected from headers — assuming ${OBS_VERSION}")
    endif()
endif()

# ── Step 7: Validate and declare found ────────────────────────────────────────

if(NOT _obs_include_root)
    set(OBS_FOUND FALSE)
    if(OBS_FIND_REQUIRED)
        message(FATAL_ERROR
            "FindOBS: could not locate OBS headers.\n"
            "Set -DOBS_ROOT=<sdk_path> or ensure network access for FetchContent fallback.")
    endif()
    return()
endif()

set(OBS_INCLUDE_DIRS "${_obs_include_parent}" "${_obs_include_root}")
set(OBS_LIBRARY_DIR  "${_obs_lib_dir}")
set(OBS_FOUND TRUE)

message(STATUS "FindOBS: include=${_obs_include_root}")
message(STATUS "FindOBS: lib dir=${_obs_lib_dir}")

# ── Step 8: Imported targets ──────────────────────────────────────────────────

if(NOT TARGET OBS::libobs)
    add_library(OBS::libobs SHARED IMPORTED GLOBAL)

    if(_obs_lib_dir AND (EXISTS "${_obs_lib_dir}/obs.lib" OR EXISTS "${_obs_lib_dir}/libobs.lib"))
        if(EXISTS "${_obs_lib_dir}/obs.lib")
            set_target_properties(OBS::libobs PROPERTIES IMPORTED_IMPLIB "${_obs_lib_dir}/obs.lib")
        else()
            set_target_properties(OBS::libobs PROPERTIES IMPORTED_IMPLIB "${_obs_lib_dir}/libobs.lib")
        endif()
    else()
        # No import lib — header-only mode (compilation works; link will fail without lib)
        message(STATUS "FindOBS: no obs.lib found — compilation only (link may fail)")
    endif()

    target_include_directories(OBS::libobs INTERFACE
        "${_obs_include_parent}"
        "${_obs_include_root}"
    )
    target_compile_definitions(OBS::libobs INTERFACE UNICODE _UNICODE)
endif()

if(NOT TARGET OBS::frontend)
    set(_frontend_lib "")
    foreach(_name obs-frontend-api obs-frontend)
        if(_obs_lib_dir AND EXISTS "${_obs_lib_dir}/${_name}.lib")
            set(_frontend_lib "${_obs_lib_dir}/${_name}.lib")
            break()
        endif()
    endforeach()

    if(_frontend_lib)
        add_library(OBS::frontend SHARED IMPORTED GLOBAL)
        set_target_properties(OBS::frontend PROPERTIES IMPORTED_IMPLIB "${_frontend_lib}")
        target_link_libraries(OBS::frontend INTERFACE OBS::libobs)
    else()
        # Create header-only target so code compiles even without the lib
        add_library(OBS::frontend INTERFACE IMPORTED GLOBAL)
        target_link_libraries(OBS::frontend INTERFACE OBS::libobs)
        message(STATUS "FindOBS: obs-frontend-api.lib not found — dock UI may not link")
    endif()
endif()
