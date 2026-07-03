param(
    [int]$Samples = 1,
    [int]$DelayMs = 1000
)

$ErrorActionPreference = "Stop"

Add-Type -TypeDefinition @"
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class ObsvmNative
{
    public const uint GENERIC_READ = 0x80000000;
    public const uint GENERIC_WRITE = 0x40000000;
    public const uint OPEN_EXISTING = 3;
    public const uint FILE_ATTRIBUTE_NORMAL = 0x00000080;

    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern SafeFileHandle CreateFileW(
        string lpFileName,
        uint dwDesiredAccess,
        uint dwShareMode,
        IntPtr lpSecurityAttributes,
        uint dwCreationDisposition,
        uint dwFlagsAndAttributes,
        IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool DeviceIoControl(
        SafeFileHandle hDevice,
        uint dwIoControlCode,
        byte[] lpInBuffer,
        int nInBufferSize,
        byte[] lpOutBuffer,
        int nOutBufferSize,
        out int lpBytesReturned,
        IntPtr lpOverlapped);

    public static SafeFileHandle Open(string path)
    {
        var h = CreateFileW(
            path,
            GENERIC_READ | GENERIC_WRITE,
            0,
            IntPtr.Zero,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            IntPtr.Zero);

        if (h.IsInvalid)
            throw new Win32Exception(Marshal.GetLastWin32Error(), path);

        return h;
    }

    public static int LastError()
    {
        return Marshal.GetLastWin32Error();
    }
}
"@

function Read-U32([byte[]]$Bytes, [int]$Offset) {
    [BitConverter]::ToUInt32($Bytes, $Offset)
}

function Read-U64([byte[]]$Bytes, [int]$Offset) {
    [BitConverter]::ToUInt64($Bytes, $Offset)
}

function New-CtlCode([uint32]$DeviceType, [uint32]$Function, [uint32]$Method, [uint32]$Access) {
    return (($DeviceType -shl 16) -bor ($Access -shl 14) -bor ($Function -shl 2) -bor $Method)
}

$ioctlGetStatus = New-CtlCode 0x8CCD 0x802 0 0
$handle = [ObsvmNative]::Open("\\.\OBSVirtualMic")

try {
    for ($i = 0; $i -lt $Samples; $i++) {
        $out = New-Object byte[] 32
        $returned = 0
        $ok = [ObsvmNative]::DeviceIoControl(
            $handle,
            $ioctlGetStatus,
            $null,
            0,
            $out,
            $out.Length,
            [ref]$returned,
            [IntPtr]::Zero)

        if (-not $ok) {
            throw "IOCTL_OBSVM_GET_STATUS failed: Win32=$([ObsvmNative]::LastError())"
        }

        [pscustomobject]@{
            Connected      = Read-U32 $out 0
            FramesReceived = Read-U32 $out 4
            FramesDropped  = Read-U32 $out 8
            BufferFillPct  = Read-U32 $out 12
            LastFrameQpc   = Read-U64 $out 16
            LatencyTicks   = Read-U64 $out 24
        }

        if ($i -lt ($Samples - 1)) {
            Start-Sleep -Milliseconds $DelayMs
        }
    }
}
finally {
    $handle.Dispose()
}
