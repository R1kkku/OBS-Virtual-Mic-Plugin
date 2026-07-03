cmake_minimum_required(VERSION 3.28)

project(obs-virtual-mic
    VERSION 0.1.0
    DESCRIPTION "OBS Studio plugin that exposes processed microphone audio as a native Windows recording device"
    HOMEPAGE_URL "https://github.com/your-org/obs-virtual-mic"
    LANGUAGES CXX
)

# ── Guards ────────────────────────────────────────────────────────────────────
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
    message(FATAL_ERROR "OBS Virtual Mic targets Windows only.")
endif()

if(NOT MSVC)
    message(FATAL_ERROR "OBS Virtual Mic requires MSVC (Visual Studio 2022). Detected: ${CMAKE_CXX_COMPILER_ID}")
endif()

# Require Visual Studio 2022 (MSVC 19.30+)
if(MSVC_VERSION LESS 1930)
    message(FATAL_ERROR
        "Visual Studio 2022 (MSVC 19.30+) required. Detected MSVC_VERSION=${MSVC_VERSION}.")
endif()

# ── C++ standard ──────────────────────────────────────────────────────────────
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Output directories ────────────────────────────────────────────────────────
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# ── CMake module path ─────────────────────────────────────────────────────────
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# ── Options ───────────────────────────────────────────────────────────────────
option(OBS_VIRTUAL_MIC_ENABLE_TESTS     "Build unit tests"                      ON)
option(OBS_VIRTUAL_MIC_DRIVER_TEST_SIGN "Sign driver with test certificate"     ON)
option(OBS_VIRTUAL_MIC_BUILD_DRIVER     "Include driver target in build"        ON)
option(OBS_VIRTUAL_MIC_BUILD_INSTALLER  "Include WiX installer target in build" OFF)

# ── Find dependencies ─────────────────────────────────────────────────────────

# OBS Studio SDK (required for plugin)
# Skip if only building shared + tests (allows CI to run without OBS installed)
if(NOT DEFINED OBS_SDK_ONLY_TESTS)
    find_package(OBS 31.0 QUIET)
    if(NOT OBS_FOUND)
        message(WARNING
            "OBS Studio SDK not found — plugin target will be skipped.\n"
            "Set -DOBS_ROOT=<path> to enable plugin build.\n"
            "shared/ and tests/ will still be built."
        )
    endif()
else()
    # OBS_SDK_ONLY_TESTS=ON: skip OBS search entirely (used in CI for shared-only builds).
    set(OBS_FOUND FALSE)
    message(STATUS "OBS SDK search skipped (OBS_SDK_ONLY_TESTS=ON)")
endif()


# Windows Driver Kit (required for driver target)
if(OBS_VIRTUAL_MIC_BUILD_DRIVER)
    find_package(WDK QUIET)
    if(NOT WDK_FOUND)
        message(WARNING
            "WDK not found — driver target will be skipped.\n"
            "Install WDK from https://learn.microsoft.com/windows-hardware/drivers/download-the-wdk"
        )
        set(OBS_VIRTUAL_MIC_BUILD_DRIVER OFF)
    endif()
endif()

# ── CTest ─────────────────────────────────────────────────────────────────────
if(OBS_VIRTUAL_MIC_ENABLE_TESTS)
    enable_testing()
    include(CTest)
endif()

# ── Subdirectories ────────────────────────────────────────────────────────────

# shared/ — always built (header-only INTERFACE target + optional tests)
add_subdirectory(shared)

# plugin/ — built when OBS SDK found
if(OBS_FOUND)
    add_subdirectory(plugin)
else()
    message(STATUS "OBS Virtual Mic: plugin/ skipped (OBS SDK not found)")
endif()

# driver/ — built when WDK found
if(OBS_VIRTUAL_MIC_BUILD_DRIVER AND WDK_FOUND)
    add_subdirectory(driver)
else()
    message(STATUS "OBS Virtual Mic: driver/ skipped")
endif()

# installer/ — opt-in only (requires WiX Toolset)
if(OBS_VIRTUAL_MIC_BUILD_INSTALLER)
    add_subdirectory(installer)
endif()

# ── Summary ───────────────────────────────────────────────────────────────────
message(STATUS "")
message(STATUS "┌─ OBS Virtual Mic ${PROJECT_VERSION} ─────────────────────────────")
message(STATUS "│  Build type      : ${CMAKE_BUILD_TYPE}")
message(STATUS "│  MSVC version    : ${MSVC_VERSION}")
message(STATUS "│  C++ standard    : ${CMAKE_CXX_STANDARD}")
message(STATUS "│  OBS SDK         : ${OBS_FOUND} ${OBS_VERSION}")
message(STATUS "│  WDK             : ${WDK_FOUND} ${WDK_VERSION}")
message(STATUS "│  Tests           : ${OBS_VIRTUAL_MIC_ENABLE_TESTS}")
message(STATUS "│  Driver          : ${OBS_VIRTUAL_MIC_BUILD_DRIVER}")
message(STATUS "│  Driver test sign: ${OBS_VIRTUAL_MIC_DRIVER_TEST_SIGN}")
message(STATUS "│  Installer       : ${OBS_VIRTUAL_MIC_BUILD_INSTALLER}")
message(STATUS "└──────────────────────────────────────────────────────")
message(STATUS "")
