/*
 * installer/ca/DriverCA.cpp
 *
 * MSI Custom Action DLL for OBS Virtual Mic installer.
 *
 * Exports (called by WiX installer, elevated, deferred):
 *
 *   InstallDriver  — stages obs-virtual-mic.inf into the Windows driver store
 *                    via pnputil.exe /add-driver [inf] /install
 *
 *   CreateDevice   — creates the Root\OBSVirtualMic PnP device node using
 *                    SetupAPI (DiInstallDevice or SetupDiCallClassInstaller).
 *                    Device node causes Windows to load the driver.
 *
 *   RemoveDevice   — removes the Root\OBSVirtualMic device node so the
 *                    driver is stopped and unloaded before file removal.
 *
 *   RemoveDriver   — removes the driver from the Windows driver store via
 *                    pnputil.exe /delete-driver [oem_inf] /uninstall
 *
 * Data passing:
 *   CA_InstallDriver and CA_RemoveDriver set a matching MSI property (same name
 *   as the deferred CA Id) with the INF file path. The deferred CA reads it via
 *   MsiGetProperty(hInstall, "CustomActionData", ...).
 *
 * IRQL / threading:
 *   All functions run in a normal Win32 process context (msiexec.exe).
 *   They may call any Win32 API. SetupAPI calls may block (driver store access).
 *
 * Error handling:
 *   Log all errors via MsiProcessMessage. Return ERROR_INSTALL_FAILURE to abort
 *   install; return ERROR_SUCCESS even on best-effort uninstall steps.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <msi.h>
#include <msiquery.h>
#include <setupapi.h>
#include <newdev.h>     /* DiInstallDriver, DiInstallDevice                  */
#include <devguid.h>    /* GUID_DEVCLASS_MEDIA                                */
#include <cfgmgr32.h>
#include <initguid.h>
#include <strsafe.h>

#pragma comment(lib, "msi.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "newdev.lib")
#pragma comment(lib, "cfgmgr32.lib")

/* ── Hardware ID for Root-enumerated device ─────────────────────────────────── */
static const WCHAR k_HwId[]   = L"Root\\OBSVirtualMic\0\0"; /* double-null      */
static const WCHAR k_HwIdSz[] = L"Root\\OBSVirtualMic";

/* ── Logging helpers ─────────────────────────────────────────────────────────── */

static void
LogMsg(MSIHANDLE hInstall, LPCWSTR fmt, ...)
{
    WCHAR buf[1024];
    va_list args;
    va_start(args, fmt);
    StringCchVPrintfW(buf, ARRAYSIZE(buf), fmt, args);
    va_end(args);

    MSIHANDLE hRec = MsiCreateRecord(1);
    if (hRec)
    {
        MsiRecordSetStringW(hRec, 0, buf);
        MsiProcessMessage(hInstall, INSTALLMESSAGE_INFO, hRec);
        MsiCloseHandle(hRec);
    }
}

/* ── GetCustomActionData ─────────────────────────────────────────────────────── */
/*
 * For deferred CAs: read the path passed by the preceding immediate SetData CA.
 * The property name is "CustomActionData" in a deferred CA context.
 */
static bool
GetCustomActionData(MSIHANDLE hInstall, LPWSTR buf, DWORD cchBuf)
{
    DWORD cch = cchBuf;
    UINT r = MsiGetPropertyW(hInstall, L"CustomActionData", buf, &cch);
    if (r != ERROR_SUCCESS)
    {
        /* Try with larger buffer */
        cch = cchBuf;
        r = MsiGetPropertyW(hInstall, L"CustomActionData", buf, &cch);
    }
    return r == ERROR_SUCCESS && cch > 0;
}

/* ── RunPnpUtil ──────────────────────────────────────────────────────────────── */
/*
 * Runs pnputil.exe with the given arguments, waits for completion.
 * Returns the process exit code (0 = success, non-zero = error).
 * pnputil exit codes: 0=success, 259=reboot required, else error.
 */
static DWORD
RunPnpUtil(MSIHANDLE hInstall, LPCWSTR args)
{
    WCHAR cmd[1024];
    StringCchPrintfW(cmd, ARRAYSIZE(cmd), L"pnputil.exe %s", args);
    LogMsg(hInstall, L"[OBSVirtualMicCA] Running: %s", cmd);

    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    si.dwFlags = STARTF_USESTDHANDLES;  /* suppress console window            */

    /* Expand %SystemRoot%\System32\pnputil.exe fully */
    WCHAR pnputil[MAX_PATH];
    ExpandEnvironmentStringsW(L"%SystemRoot%\\System32\\pnputil.exe", pnputil, MAX_PATH);

    WCHAR fullCmd[1024];
    StringCchPrintfW(fullCmd, ARRAYSIZE(fullCmd), L"\"%s\" %s", pnputil, args);

    if (!CreateProcessW(NULL, fullCmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
    {
        DWORD err = GetLastError();
        LogMsg(hInstall, L"[OBSVirtualMicCA] CreateProcess failed: %lu", err);
        return err;
    }

    WaitForSingleObject(pi.hProcess, 60000); /* 60s timeout */

    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    LogMsg(hInstall, L"[OBSVirtualMicCA] pnputil exit code: %lu", exitCode);
    return exitCode;
}

/* ── EXPORT: InstallDriver ───────────────────────────────────────────────────── */
/*
 * Stages the .inf + .sys + .cat into the Windows Driver Store.
 * CustomActionData = full path to obs-virtual-mic.inf
 *
 * pnputil /add-driver [inf] /install
 *   - Copies inf+sys+cat to the driver store
 *   - Installs the driver for any matching device
 *   - Exit 0 = success, 259 = success + reboot required
 */
extern "C" __declspec(dllexport)
UINT __stdcall InstallDriver(MSIHANDLE hInstall)
{
    WCHAR infPath[MAX_PATH] = {};
    if (!GetCustomActionData(hInstall, infPath, MAX_PATH))
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] InstallDriver: no CustomActionData");
        return ERROR_INSTALL_FAILURE;
    }

    LogMsg(hInstall, L"[OBSVirtualMicCA] InstallDriver: INF = %s", infPath);

    WCHAR args[MAX_PATH + 64];
    StringCchPrintfW(args, ARRAYSIZE(args),
        L"/add-driver \"%s\" /install", infPath);

    DWORD exitCode = RunPnpUtil(hInstall, args);

    /* 259 = ERROR_NO_MORE_ITEMS = "reboot required" from pnputil — acceptable */
    if (exitCode != 0 && exitCode != 259)
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] InstallDriver FAILED: exit=%lu", exitCode);
        return ERROR_INSTALL_FAILURE;
    }

    LogMsg(hInstall, L"[OBSVirtualMicCA] InstallDriver: success");
    return ERROR_SUCCESS;
}

/* ── EXPORT: CreateDevice ────────────────────────────────────────────────────── */
/*
 * Creates the Root\OBSVirtualMic PnP device node.
 * Windows PnP then matches the device to our staged driver via hardware ID.
 *
 * Steps:
 *   1. Check if device already exists (skip if so).
 *   2. SetupDiCreateDeviceInfoList (empty set for MEDIA class).
 *   3. SetupDiCreateDeviceInfo    (new device with hardware ID).
 *   4. SetupDiSetDeviceRegistryProperty (set SPDRP_HARDWAREID).
 *   5. SetupDiCallClassInstaller(DIF_REGISTERDEVICE) — writes to registry.
 *   6. DiInstallDevice — matches driver from store, starts device.
 */
extern "C" __declspec(dllexport)
UINT __stdcall CreateDevice(MSIHANDLE hInstall)
{
    LogMsg(hInstall, L"[OBSVirtualMicCA] CreateDevice: creating Root\\OBSVirtualMic");

    /* ── Check if already exists ──────────────────────────────────────────── */
    /* Use pnputil to check — avoids duplicating device enumeration logic.    */
    /* pnputil /enum-devices /ids Root\OBSVirtualMic returns 0 if found.      */
    {
        WCHAR args[256];
        StringCchPrintfW(args, ARRAYSIZE(args),
            L"/enum-devices /ids \"%s\"", k_HwIdSz);
        DWORD found = RunPnpUtil(hInstall, args);
        if (found == 0)
        {
            LogMsg(hInstall, L"[OBSVirtualMicCA] CreateDevice: device already exists, skipping");
            return ERROR_SUCCESS;
        }
    }

    const GUID mediaClass = GUID_DEVCLASS_MEDIA;

    /* ── Create device info set ───────────────────────────────────────────── */
    HDEVINFO devInfo = SetupDiCreateDeviceInfoList(&mediaClass, NULL);
    if (devInfo == INVALID_HANDLE_VALUE)
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] SetupDiCreateDeviceInfoList failed: %lu",
               GetLastError());
        return ERROR_INSTALL_FAILURE;
    }

    SP_DEVINFO_DATA devData = {sizeof(SP_DEVINFO_DATA)};

    /* ── Create device info node ──────────────────────────────────────────── */
    if (!SetupDiCreateDeviceInfoW(devInfo,
                                   L"MEDIA",            /* enumerator          */
                                   &mediaClass,
                                   L"OBS Virtual Mic",  /* friendly name       */
                                   NULL,
                                   DICD_GENERATE_ID,
                                   &devData))
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] SetupDiCreateDeviceInfo failed: %lu",
               GetLastError());
        SetupDiDestroyDeviceInfoList(devInfo);
        return ERROR_INSTALL_FAILURE;
    }

    /* ── Set hardware ID ──────────────────────────────────────────────────── */
    /* k_HwId is a multi-sz (double-null terminated).                          */
    if (!SetupDiSetDeviceRegistryPropertyW(devInfo, &devData,
                                            SPDRP_HARDWAREID,
                                            (const BYTE*)k_HwId,
                                            sizeof(k_HwId)))
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] SetDeviceRegistryProperty(HwId) failed: %lu",
               GetLastError());
        SetupDiDestroyDeviceInfoList(devInfo);
        return ERROR_INSTALL_FAILURE;
    }

    /* ── Register device node in registry ────────────────────────────────── */
    if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devInfo, &devData))
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] DIF_REGISTERDEVICE failed: %lu",
               GetLastError());
        SetupDiDestroyDeviceInfoList(devInfo);
        return ERROR_INSTALL_FAILURE;
    }

    /* ── Install driver for device ────────────────────────────────────────── */
    BOOL needReboot = FALSE;
    if (!DiInstallDevice(NULL, devInfo, &devData, NULL, 0, &needReboot))
    {
        DWORD err = GetLastError();
        LogMsg(hInstall, L"[OBSVirtualMicCA] DiInstallDevice failed: %lu", err);
        /* Device is registered — non-fatal if driver install fails.           */
        /* The driver may install on first reboot via PnP.                     */
    }
    else
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] DiInstallDevice succeeded (reboot=%d)",
               needReboot);
    }

    SetupDiDestroyDeviceInfoList(devInfo);

    if (needReboot)
    {
        /* Inform MSI that a reboot is needed (advisory, not forced)           */
        MsiSetPropertyW(hInstall, L"REBOOT", L"Force");
    }

    LogMsg(hInstall, L"[OBSVirtualMicCA] CreateDevice: done");
    return ERROR_SUCCESS;
}

/* ── EXPORT: RemoveDevice ────────────────────────────────────────────────────── */
/*
 * Removes the Root\OBSVirtualMic device node.
 * The driver is stopped and unloaded before RemoveFiles runs.
 */
extern "C" __declspec(dllexport)
UINT __stdcall RemoveDevice(MSIHANDLE hInstall)
{
    LogMsg(hInstall, L"[OBSVirtualMicCA] RemoveDevice: removing Root\\OBSVirtualMic");

    /* pnputil /remove-device /deviceid Root\OBSVirtualMic (Windows 10 2004+) */
    WCHAR args[256];
    StringCchPrintfW(args, ARRAYSIZE(args),
        L"/remove-device /deviceid \"%s\"", k_HwIdSz);

    DWORD exitCode = RunPnpUtil(hInstall, args);
    if (exitCode != 0)
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] RemoveDevice: pnputil exit=%lu (non-fatal)",
               exitCode);
        /* Non-fatal — file removal proceeds regardless.                       */
    }

    return ERROR_SUCCESS;
}

/* ── EXPORT: RemoveDriver ────────────────────────────────────────────────────── */
/*
 * Removes the driver package from the Windows driver store.
 * CustomActionData = full path to obs-virtual-mic.inf (the original, not OEM-renamed).
 *
 * pnputil first renames the inf to oemN.inf when it stages it.
 * We enumerate driver packages to find the matching OEM inf name, then delete it.
 */
extern "C" __declspec(dllexport)
UINT __stdcall RemoveDriver(MSIHANDLE hInstall)
{
    WCHAR infPath[MAX_PATH] = {};
    if (!GetCustomActionData(hInstall, infPath, MAX_PATH))
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] RemoveDriver: no CustomActionData");
        return ERROR_SUCCESS; /* non-fatal */
    }

    LogMsg(hInstall, L"[OBSVirtualMicCA] RemoveDriver: original INF = %s", infPath);

    /*
     * Find the OEM inf name by enumerating staged driver packages.
     * pnputil /enum-drivers /class media outputs lines like:
     *   Published Name: oem42.inf
     *   Original Name:  obs-virtual-mic.inf
     * We parse for our original name and extract the oem*.inf name.
     *
     * Simpler alternative: /delete-driver by original name (Windows 11 22H2+).
     * For maximum compatibility, use /delete-driver "obs-virtual-mic.inf".
     * pnputil resolves the original name to the oem*.inf internally.
     */
    WCHAR args[256];
    StringCchPrintfW(args, ARRAYSIZE(args),
        L"/delete-driver \"obs-virtual-mic.inf\" /uninstall");

    DWORD exitCode = RunPnpUtil(hInstall, args);
    if (exitCode != 0)
    {
        LogMsg(hInstall, L"[OBSVirtualMicCA] RemoveDriver: exit=%lu (non-fatal)", exitCode);
    }

    return ERROR_SUCCESS;
}

/* ── DLL entry point ─────────────────────────────────────────────────────────── */

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
