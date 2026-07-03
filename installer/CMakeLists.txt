cmake_minimum_required(VERSION 3.28)

# ── Installer guard ───────────────────────────────────────────────────────────
if(NOT OBS_VIRTUAL_MIC_BUILD_INSTALLER)
    message(FATAL_ERROR "installer/ configured but OBS_VIRTUAL_MIC_BUILD_INSTALLER=OFF")
endif()

# ── Custom Action DLL (must be built before WiX runs) ─────────────────────────
add_subdirectory(ca)

# ── Find WiX v4 ───────────────────────────────────────────────────────────────
#
# WiX v4 ships as a .NET tool: dotnet tool install --global wix
# The CLI is: wix.exe build [options] *.wxs -o output.msi
#
# If WiX is installed as a dotnet global tool, it appears in:
#   %USERPROFILE%\.dotnet\tools\wix.exe
# Or in PATH if the dotnet tools directory is on PATH (it usually is).

find_program(WIX_EXECUTABLE wix
    HINTS
        "$ENV{USERPROFILE}\\.dotnet\\tools"
        "$ENV{LOCALAPPDATA}\\Microsoft\\dotnet\\tools"
    DOC "WiX v4 CLI (wix.exe)")

if(NOT WIX_EXECUTABLE)
    message(WARNING
        "wix.exe not found — MSI will not be built.\n"
        "Install WiX v4: dotnet tool install --global wix")
    return()
endif()

message(STATUS "installer: wix.exe found at ${WIX_EXECUTABLE}")

# ── Resolve input paths ────────────────────────────────────────────────────────
# These are set by the root build system after all targets are built.
# Use generator expressions to get the actual output paths per configuration.

set(DRIVER_BIN_DIR  "$<TARGET_FILE_DIR:obs-virtual-mic-driver>")
set(PLUGIN_BIN_DIR  "$<TARGET_FILE_DIR:obs-virtual-mic>")
set(CA_BIN_DIR      "$<TARGET_FILE_DIR:DriverCA>")
set(VERSION         "${PROJECT_VERSION}")
set(MSI_OUTPUT      "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/obs-virtual-mic-${VERSION}-x64.msi")

# ── WiX build command ─────────────────────────────────────────────────────────
#
# wix.exe build:
#   -arch x64                  — 64-bit MSI
#   -d DriverBinDir=...        — variable substitutions ($(DriverBinDir) in .wxs)
#   -ext WixToolset.UI.wixext  — UI extension for WixUI_InstallDir
#   -o output.msi              — output path
#   OBSVirtualMic.wxs          — source file
#
# The installer build depends on:
#   - obs-virtual-mic-driver (driver .sys/.inf)
#   - obs-virtual-mic         (plugin .dll)
#   - DriverCA                (custom action .dll)
#   - obs-virtual-mic.cat     (signed catalog — created by sign step)

# Copy LICENSE.rtf to output directory so WiX finds it locally
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.rtf"
    "${CMAKE_CURRENT_BINARY_DIR}/LICENSE.rtf"
    COPYONLY
)

add_custom_target(obs-virtual-mic-installer
    COMMAND "${WIX_EXECUTABLE}" build
        -arch x64
        -d "DriverBinDir=${DRIVER_BIN_DIR}"
        -d "PluginBinDir=${PLUGIN_BIN_DIR}"
        -d "CABinDir=${CA_BIN_DIR}"
        -d "Version=${VERSION}"
        -ext WixToolset.UI.wixext
        -o "${MSI_OUTPUT}"
        "${CMAKE_CURRENT_SOURCE_DIR}/OBSVirtualMic.wxs"
    DEPENDS
        obs-virtual-mic-driver
        obs-virtual-mic
        DriverCA
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    COMMENT "Building OBS Virtual Mic MSI installer v${VERSION}"
    VERBATIM
)

# ── Sign the MSI (release builds only) ────────────────────────────────────────
#
# For release: sign the MSI with an EV code-signing certificate.
# Set OBS_VIRTUAL_MIC_SIGN_CERT to the certificate thumbprint.
# Uses signtool.exe with /sha1 to select the cert by thumbprint.
#
# For development: leave unsigned (user must bypass SmartScreen).

if(DEFINED OBS_VIRTUAL_MIC_SIGN_CERT AND OBS_VIRTUAL_MIC_SIGN_CERT)
    find_program(SIGNTOOL signtool HINTS
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.22621.0/x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.19041.0/x64"
    )

    if(SIGNTOOL)
        add_custom_command(TARGET obs-virtual-mic-installer POST_BUILD
            COMMAND "${SIGNTOOL}" sign
                /fd  SHA256
                /td  SHA256
                /tr  http://timestamp.digicert.com
                /sha1 "${OBS_VIRTUAL_MIC_SIGN_CERT}"
                "${MSI_OUTPUT}"
            COMMENT "Signing MSI installer"
            VERBATIM
        )
        message(STATUS "installer: MSI signing enabled (cert=${OBS_VIRTUAL_MIC_SIGN_CERT})")
    else()
        message(WARNING "installer: signtool.exe not found — MSI will not be signed")
    endif()
endif()

message(STATUS "installer: target 'obs-virtual-mic-installer' configured → ${MSI_OUTPUT}")
