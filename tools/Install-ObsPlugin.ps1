param(
    [string]$BuildConfig = "Debug",
    [string]$ObsRoot = "C:\Program Files\obs-studio",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
$CMakeExe = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$BuiltDll = Join-Path $ProjectRoot "build\debug\bin\$BuildConfig\obs-virtual-mic.dll"
$ObsPluginDir = Join-Path $ObsRoot "obs-plugins\64bit"
$TargetDll = Join-Path $ObsPluginDir "obs-virtual-mic.dll"
$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

Write-Host "OBS Virtual Mic plugin install" -ForegroundColor Cyan
Write-Host "Project: $ProjectRoot"
Write-Host "Target:  $TargetDll"

if (-not $isAdmin -and $ObsRoot -like "C:\Program Files*") {
    throw "Administrator PowerShell is required to install into: $ObsRoot"
}

if (-not $SkipBuild) {
    if (-not (Test-Path $CMakeExe)) {
        throw "CMake not found at: $CMakeExe"
    }

    Write-Host "Building obs-virtual-mic ($BuildConfig)..." -ForegroundColor Cyan
    & $CMakeExe --build (Join-Path $ProjectRoot "build\debug") --target obs-virtual-mic --config $BuildConfig
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed with exit code $LASTEXITCODE"
    }
}

if (-not (Test-Path $BuiltDll)) {
    throw "Built DLL not found: $BuiltDll"
}

if (-not (Test-Path $ObsPluginDir)) {
    throw "OBS plugin directory not found: $ObsPluginDir"
}

$obsProcesses = Get-Process obs64, obs32 -ErrorAction SilentlyContinue
if ($obsProcesses) {
    Write-Host "Closing OBS so the DLL can be replaced..." -ForegroundColor Yellow
    $obsProcesses | Stop-Process -Force
    Start-Sleep -Seconds 2
}

if (Test-Path $TargetDll) {
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $BackupDll = "$TargetDll.bak-$stamp"
    Write-Host "Backing up current DLL to: $BackupDll"
    Copy-Item -LiteralPath $TargetDll -Destination $BackupDll -Force
}

Write-Host "Copying rebuilt plugin DLL..." -ForegroundColor Cyan
Copy-Item -LiteralPath $BuiltDll -Destination $TargetDll -Force

$installed = Get-Item -LiteralPath $TargetDll
Write-Host "Installed: $($installed.FullName)" -ForegroundColor Green
Write-Host "Size:      $($installed.Length) bytes"
Write-Host "Modified:  $($installed.LastWriteTime)"
Write-Host ""
Write-Host "Start OBS, keep your mic source assigned to track 1, and test filters/volume again." -ForegroundColor Green
