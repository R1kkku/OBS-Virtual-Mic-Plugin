# OBS Virtual Mic

> A OBS Studio plugin that exposes OBS's processed microphone audio as a native Windows recording device — no VB-CABLE, no VoiceMeeter, no manual routing.

## Workflow

```
Microphone → OBS Filters → OBS Virtual Mic → Discord / Zoom / Teams / Games
```

Windows sees **Microphone (OBS Virtual Mic)** as a standard recording device. Select it in any application.

## Requirements

- Windows 10 / 11 (x64)
- OBS Studio 31+
- Visual Studio 2022 (to build)
- Windows Driver Kit (WDK) 10.0.26100+ (to build driver)

## Build

```powershell
# Configure (Debug)
cmake --preset debug

# Build
cmake --build build/debug --config Debug

# Test
ctest --preset debug
```

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for design details.

## License

GPLv2 — compatible with OBS Studio.
