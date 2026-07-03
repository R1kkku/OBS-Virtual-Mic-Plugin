cmake_minimum_required(VERSION 3.28)

# ── DriverCA.dll — MSI Custom Action DLL ─────────────────────────────────────
#
# A regular Win32 DLL (not kernel mode, not OBS plugin).
# Loaded by msiexec.exe during installation — must be 64-bit.
#
# Links: msi.lib, setupapi.lib, newdev.lib, cfgmgr32.lib
# These ship with the Windows SDK (not WDK).
#
# The DLL is embedded in the MSI via WiX <Binary Id="DriverCA" SourceFile="DriverCA.dll"/>.
# It must be built BEFORE wix.exe is invoked to build the .msi.

add_library(DriverCA SHARED
    DriverCA.cpp
    DriverCA.def
)

target_compile_definitions(DriverCA PRIVATE
    WIN32_LEAN_AND_MEAN
    UNICODE
    _UNICODE
    NOMINMAX
    _WIN32_WINNT=0x0A00
)

target_compile_options(DriverCA PRIVATE
    /W3
    /WX
    /MT          # Static CRT: msiexec.exe may not ship the MSVC runtime DLLs
    /GR-         # No RTTI
    /EHsc        # Standard C++ exception handling (MSI API may throw on bad data)
)

set_target_properties(DriverCA PROPERTIES
    OUTPUT_NAME "DriverCA"
    SUFFIX      ".dll"
    # No MSVC runtime dependency via /MT above
)

# Windows SDK libs — always present on Windows
target_link_libraries(DriverCA PRIVATE
    msi
    setupapi
    newdev      # DiInstallDriver, DiInstallDevice
    cfgmgr32    # CM_Get_Device_ID etc.
    strsafe     # StringCchPrintfW (header-only but needs this on old SDKs)
)

# Build for the installer's platform (must match MSI architecture = x64)
# CMake should be invoked with -A x64 for the installer build.

message(STATUS "installer/ca: DriverCA.dll configured")
