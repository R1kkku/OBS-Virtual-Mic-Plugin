cmake_minimum_required(VERSION 3.28)

# ── Guard ─────────────────────────────────────────────────────────────────────
if(NOT WDK_FOUND)
    message(FATAL_ERROR "driver/ configured but WDK_FOUND is false")
endif()

# Remove runtime checks (/RTC1) from debug flags — kernel drivers don't have user CRT
string(REPLACE "/RTC1" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")

# ── Driver target ─────────────────────────────────────────────────────────────
#
# obs-virtual-mic.sys is a kernel-mode MODULE.
# MODULE (not SHARED) because it is loaded by the OS — not linked by other targets.
#
# Source files are .cpp compiled with /kernel which restricts C++ to:
#   - No exceptions (implicit /EHs-)
#   - No RTTI      (implicit /GR-)
#   - No standard library (no STL, no CRT — we use ntddk.h)
#   - No static constructors (g_Ctx must be POD — zero-initialized by OS loader)
#
# Includes:
#   driver/include/    — ObsvmShared.h (kernel-safe protocol declarations)
#   driver/src/        — internal headers (ObsvmDriver.h, Descriptors.h)
#   [WDK include paths added automatically by obs_virtual_mic_apply_driver_flags]

add_library(obs-virtual-mic-driver MODULE
    src/Driver.cpp
    src/Ipc.cpp
    src/Device.cpp
    src/Pin.cpp
)

# Rename output to .sys (kernel drivers use .sys extension, not .dll)
set_target_properties(obs-virtual-mic-driver PROPERTIES
    OUTPUT_NAME    "obs-virtual-mic"
    SUFFIX         ".sys"
    GENERATE_MANIFEST OFF
    # PDB for kernel debugging (WinDbg, kd, driver verifier crash analysis)
    PDB_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    # No C++ runtime dependency — kernel code must not call CRT functions
    LINK_FLAGS     "/NODEFAULTLIB /DRIVER /SUBSYSTEM:NATIVE /ENTRY:DriverEntry /INCREMENTAL:NO /MANIFEST:NO"
)

target_include_directories(obs-virtual-mic-driver
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"   # ObsvmShared.h
        "${CMAKE_CURRENT_SOURCE_DIR}/src"       # ObsvmDriver.h, Descriptors.h
)

# ── WDK libraries ─────────────────────────────────────────────────────────────
target_link_libraries(obs-virtual-mic-driver
    PRIVATE
        WDK::Wdm        # ntddk.h + core kernel functions (KeXxx, ExXxx, IoXxx)
        WDK::Ks         # AVStream: KsInitializeDriver, KsCreateFilterFactory, etc.
        WDK::Ksmedia    # Audio KS types: KSDATARANGE_AUDIO, KSDATAFORMAT_WAVEFORMATEX
        WDK::Ntstrsafe  # RtlStringCchPrintfW (safe string formatting in kernel)
)

# ── Driver compile/link flags ─────────────────────────────────────────────────
# obs_virtual_mic_apply_driver_flags() is defined in cmake/FindWDK.cmake.
# It applies: /kernel, /Zl (omit default lib), WDK include paths, pool tag
# warning suppression, checked/free build selection, and WPP tracing setup.
if(COMMAND obs_virtual_mic_apply_driver_flags)
    obs_virtual_mic_apply_driver_flags(obs-virtual-mic-driver)
else()
    # Fallback: apply minimal kernel flags manually
    message(WARNING "obs_virtual_mic_apply_driver_flags not found — applying minimal flags")
    target_compile_options(obs-virtual-mic-driver PRIVATE
        /kernel         # Restrict C++ for kernel mode
        /Zl             # Omit default library name from .obj
        /GF             # Enable string pooling
        /GR-            # Disable RTTI
        /EHs-           # Disable exception handling (synchronous)
        /EHa-           # Disable exception handling (asynchronous)
        /W4             # Warning level 4
        /WX             # Warnings as errors
        /wd4100         # Unreferenced formal parameter (common in dispatch tables)
        /wd4200         # Zero-sized array in struct (flexible array member)
    )
    target_compile_definitions(obs-virtual-mic-driver PRIVATE
        _KERNEL_MODE
        WINVER=0x0A00
        _WIN32_WINNT=0x0A00
        NTDDI_VERSION=0x0A000007  # Windows 10 1903 (for ExAllocatePool2)
        POOL_NX_OPTIN=1           # Default to NX pool (security best practice)
    )
endif()

# Kernel driver specific configuration overrides
target_compile_definitions(obs-virtual-mic-driver PRIVATE NTSTRSAFE_LIB)
set_target_properties(obs-virtual-mic-driver PROPERTIES OUTPUT_NAME "obs-virtual-mic")

# ── INF file ──────────────────────────────────────────────────────────────────
# Copy INF to output directory for easy packaging.
add_custom_command(TARGET obs-virtual-mic-driver POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
        "${CMAKE_CURRENT_SOURCE_DIR}/inf/obs-virtual-mic.inf"
        "$<TARGET_FILE_DIR:obs-virtual-mic-driver>/obs-virtual-mic.inf"
    COMMENT "Copying INF file to build output directory"
)

# ── Dev convenience: sign driver in test mode ─────────────────────────────────
# Requires: OBS_VIRTUAL_MIC_DRIVER_TEST_SIGN=ON (default) and signtool.exe
# in PATH. Creates a self-signed test cert if not already present.
#
# WARNING: Installing a test-signed driver requires:
#   1. bcdedit /set testsigning on   (then reboot)
#   2. OR boot with Secure Boot disabled
#
if(OBS_VIRTUAL_MIC_DRIVER_TEST_SIGN)
    find_program(SIGNTOOL signtool HINTS
        "C:/Program Files (x86)/Windows Kits/10/bin/${WDK_VERSION}/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22621.0/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.19041.0/x64"
    )

    if(SIGNTOOL)
        add_custom_command(TARGET obs-virtual-mic-driver POST_BUILD
            COMMAND "${SIGNTOOL}" sign
                /fd  SHA256
                /a                              # Auto-select best cert
                /t   http://timestamp.digicert.com
                "$<TARGET_FILE:obs-virtual-mic-driver>"
            COMMENT "Test-signing obs-virtual-mic.sys"
            VERBATIM
        )
        message(STATUS "driver: test-sign step enabled (signtool found)")
    else()
        message(WARNING "driver: signtool.exe not found — driver will not be signed")
    endif()
endif()

# ── Catalog generation ────────────────────────────────────────────────────────
find_program(INF2CAT inf2cat HINTS
    "C:/Program Files (x86)/Windows Kits/10/bin/${WDK_VERSION}/x86"
)
if(INF2CAT)
    add_custom_command(TARGET obs-virtual-mic-driver POST_BUILD
        COMMAND "${INF2CAT}"
            /driver:"$<TARGET_FILE_DIR:obs-virtual-mic-driver>"
            /os:10_x64
        COMMENT "Generating driver catalog file (inf2cat)"
    )
    if(OBS_VIRTUAL_MIC_DRIVER_TEST_SIGN AND SIGNTOOL)
        add_custom_command(TARGET obs-virtual-mic-driver POST_BUILD
            COMMAND "${SIGNTOOL}" sign
                /fd  SHA256
                /a
                /t   http://timestamp.digicert.com
                "$<TARGET_FILE_DIR:obs-virtual-mic-driver>/obs-virtual-mic.cat"
            COMMENT "Test-signing obs-virtual-mic.cat"
            VERBATIM
        )
    endif()
    message(STATUS "driver: inf2cat catalog step enabled")
else()
    message(WARNING "driver: inf2cat not found — catalog file will not be generated")
endif()

message(STATUS "driver: obs-virtual-mic.sys configured")
