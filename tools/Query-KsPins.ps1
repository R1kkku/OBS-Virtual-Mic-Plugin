param(
    [string]$DevicePattern = "ROOT#MEDIA#0000"
)

$ErrorActionPreference = "Stop"

Add-Type -TypeDefinition @"
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class KsNative
{
    public const uint GENERIC_READ = 0x80000000;
    public const uint GENERIC_WRITE = 0x40000000;
    public const uint FILE_SHARE_READ = 0x00000001;
    public const uint FILE_SHARE_WRITE = 0x00000002;
    public const uint OPEN_EXISTING = 3;
    public const uint IOCTL_KS_PROPERTY = 0x002F0003;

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
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            IntPtr.Zero,
            OPEN_EXISTING,
            0,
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

function Write-U32([byte[]]$Bytes, [int]$Offset, [uint32]$Value) {
    [void]([BitConverter]::GetBytes($Value).CopyTo($Bytes, $Offset))
}

function New-KsProperty([Guid]$Set, [uint32]$Id, [uint32]$Flags) {
    $bytes = New-Object byte[] 24
    [void]($Set.ToByteArray().CopyTo($bytes, 0))
    Write-U32 $bytes 16 $Id
    Write-U32 $bytes 20 $Flags
    return ,$bytes
}

function New-KsPinProperty([Guid]$Set, [uint32]$Id, [uint32]$Flags, [uint32]$PinId) {
    $bytes = New-Object byte[] 32
    $propertyBytes = New-KsProperty $Set $Id $Flags
    [void]($propertyBytes.CopyTo($bytes, 0))
    Write-U32 $bytes 24 $PinId
    Write-U32 $bytes 28 0
    return ,$bytes
}

function Invoke-KsProperty([Microsoft.Win32.SafeHandles.SafeFileHandle]$Handle, [byte[]]$InputBytes, [int]$OutSize) {
    $out = New-Object byte[] $OutSize
    $returned = 0
    $ok = [KsNative]::DeviceIoControl($Handle, [KsNative]::IOCTL_KS_PROPERTY, $InputBytes, $InputBytes.Length, $out, $out.Length, [ref]$returned, [IntPtr]::Zero)
    [pscustomobject]@{
        Ok = $ok
        Error = if ($ok) { 0 } else { [KsNative]::LastError() }
        Returned = $returned
        Bytes = $out
    }
}

function Read-U32([byte[]]$Bytes, [int]$Offset) {
    [BitConverter]::ToUInt32($Bytes, $Offset)
}

function Read-Guid([byte[]]$Bytes, [int]$Offset) {
    $g = New-Object byte[] 16
    [Array]::Copy($Bytes, $Offset, $g, 0, 16)
    [Guid]::new($g)
}

function Format-GuidName([Guid]$Guid) {
    switch ($Guid.ToString().ToUpperInvariant()) {
        "DFF21BE1-F70F-11D0-B917-00A0C9223196" { "KSNODETYPE_MICROPHONE"; break }
        "FB6C4281-0353-11D1-905F-0000C0CC16BA" { "PINNAME_CAPTURE"; break }
        "6994AD04-93EF-11D0-A3CC-00A0C9223196" { "KSCATEGORY_AUDIO"; break }
        "65E8773D-8F56-11D0-A3B9-00A0C9223196" { "KSCATEGORY_CAPTURE"; break }
        "73647561-0000-0010-8000-00AA00389B71" { "KSDATAFORMAT_TYPE_AUDIO"; break }
        "00000001-0000-0010-8000-00AA00389B71" { "KSDATAFORMAT_SUBTYPE_PCM"; break }
        "00000003-0000-0010-8000-00AA00389B71" { "KSDATAFORMAT_SUBTYPE_IEEE_FLOAT"; break }
        "05589F81-C356-11CE-BF01-00AA0055595A" { "KSDATAFORMAT_SPECIFIER_WAVEFORMATEX"; break }
        default { $Guid.ToString() }
    }
}

$pinSet = [Guid]"8C134960-51AD-11CF-878A-94F801C10000"
$get = [uint32]1

$interfaces = pnputil /enum-interfaces /enabled
$paths = @()
for ($i = 0; $i -lt $interfaces.Count; $i++) {
    if ($interfaces[$i] -like "Interface Path:*$DevicePattern*") {
        $paths += ($interfaces[$i] -replace "^Interface Path:\s*", "").Trim()
    }
}

if (-not $paths) {
    throw "No enabled interfaces found for pattern '$DevicePattern'."
}

foreach ($path in $paths) {
    Write-Host ""
    Write-Host "Interface: $path" -ForegroundColor Cyan

    try {
        $handle = [KsNative]::Open($path)
    } catch {
        Write-Host "Open failed: $($_.Exception.Message)" -ForegroundColor Red
        continue
    }

    try {
        $ctypes = Invoke-KsProperty $handle (New-KsProperty $pinSet 1 $get) 4
        if (-not $ctypes.Ok) {
            Write-Host "KSPROPERTY_PIN_CTYPES failed: Win32=$($ctypes.Error)" -ForegroundColor Yellow
            continue
        }

        $pinCount = Read-U32 $ctypes.Bytes 0
        Write-Host "Pin count: $pinCount"

        for ($pin = 0; $pin -lt $pinCount; $pin++) {
            Write-Host "Pin $pin" -ForegroundColor Green

            $cinst = Invoke-KsProperty $handle (New-KsPinProperty $pinSet 0 $get $pin) 8
            if ($cinst.Ok) {
                Write-Host "  CInstances Possible=$(Read-U32 $cinst.Bytes 0) Current=$(Read-U32 $cinst.Bytes 4)"
            } else {
                Write-Host "  CInstances failed Win32=$($cinst.Error)"
            }

            $flow = Invoke-KsProperty $handle (New-KsPinProperty $pinSet 2 $get $pin) 4
            if ($flow.Ok) {
                Write-Host "  DataFlow=$(Read-U32 $flow.Bytes 0) (1=IN, 2=OUT)"
            } else {
                Write-Host "  DataFlow failed Win32=$($flow.Error)"
            }

            $comm = Invoke-KsProperty $handle (New-KsPinProperty $pinSet 7 $get $pin) 4
            if ($comm.Ok) {
                Write-Host "  Communication=$(Read-U32 $comm.Bytes 0) (1=SINK, 2=SOURCE, 3=BOTH, 4=BRIDGE)"
            } else {
                Write-Host "  Communication failed Win32=$($comm.Error)"
            }

            $cat = Invoke-KsProperty $handle (New-KsPinProperty $pinSet 11 $get $pin) 16
            if ($cat.Ok) {
                $guid = Read-Guid $cat.Bytes 0
                Write-Host "  Category=$(Format-GuidName $guid)"
            } else {
                Write-Host "  Category failed Win32=$($cat.Error)"
            }

            $ranges = Invoke-KsProperty $handle (New-KsPinProperty $pinSet 3 $get $pin) 4096
            if ($ranges.Ok) {
                $size = Read-U32 $ranges.Bytes 0
                $count = Read-U32 $ranges.Bytes 4
                Write-Host "  DataRanges Size=$size Count=$count Returned=$($ranges.Returned)"
                $off = 8
                for ($r = 0; $r -lt $count; $r++) {
                    $formatSize = Read-U32 $ranges.Bytes $off
                    $sampleSize = Read-U32 $ranges.Bytes ($off + 8)
                    $major = Read-Guid $ranges.Bytes ($off + 16)
                    $sub = Read-Guid $ranges.Bytes ($off + 32)
                    $spec = Read-Guid $ranges.Bytes ($off + 48)
                    $maxChannels = Read-U32 $ranges.Bytes ($off + 64)
                    $minBits = Read-U32 $ranges.Bytes ($off + 68)
                    $maxBits = Read-U32 $ranges.Bytes ($off + 72)
                    $minHz = Read-U32 $ranges.Bytes ($off + 76)
                    $maxHz = Read-U32 $ranges.Bytes ($off + 80)
                    Write-Host "    Range $r FormatSize=$formatSize SampleSize=$sampleSize"
                    Write-Host "      Major=$(Format-GuidName $major)"
                    Write-Host "      Sub=$(Format-GuidName $sub)"
                    Write-Host "      Spec=$(Format-GuidName $spec)"
                    if ($formatSize -ge 88) {
                        Write-Host "      MaxChannels=$maxChannels Bits=$minBits-$maxBits Hz=$minHz-$maxHz"
                    }
                    $off += $formatSize
                }
            } else {
                Write-Host "  DataRanges failed Win32=$($ranges.Error)"
            }
        }
    } finally {
        $handle.Dispose()
    }
}
