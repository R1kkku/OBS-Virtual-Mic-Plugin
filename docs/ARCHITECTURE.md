# OBS Virtual Mic — Architecture

## Overview

OBS Virtual Mic exposes OBS Studio's processed microphone audio as a native Windows recording device (`Microphone (OBS Virtual Mic)`), eliminating the need for VB-CABLE or VoiceMeeter.

## Layered Architecture

```
┌──────────────────────────────────────────────────┐
│               OBS Studio (host process)           │
│  ┌────────────────────────────────────────────┐  │
│  │           Plugin Layer                     │  │
│  │  - OBS plugin registration                 │  │
│  │  - Audio source filter                     │  │
│  │  - Dock UI (Qt)                            │  │
│  │  - Configuration                           │  │
│  └────────────────┬───────────────────────────┘  │
└───────────────────│──────────────────────────────┘
                    │  (SPSC push — lock-free)
                    ▼
┌──────────────────────────────────────────────────┐
│           Audio Transport Layer (user mode)       │
│  - SpscRingBuffer<AudioFrame, 16>                 │
│  - IPC thread (1ms poll loop)                     │
│  - Frame interleaving (planar → interleaved)      │
└────────────────────┬─────────────────────────────┘
                     │  (MMF write + Event signal)
                     ▼
┌──────────────────────────────────────────────────┐
│             IPC Layer                             │
│  User mode:   CreateFileMapping, CreateEvent      │
│  Shared:      SharedMemoryLayout (exact POD)      │
│  Kernel mode: ZwOpenSection,                      │
│               MmMapViewInSystemSpace              │
└────────────────────┬─────────────────────────────┘
                     │  (driver reads from MMF)
                     ▼
┌──────────────────────────────────────────────────┐
│         Driver Layer (kernel mode)                │
│  - AVStream virtual capture filter               │
│  - KSCATEGORY_CAPTURE endpoint                   │
│  - Worker thread & pin processing                │
│  - AVStream software clock                       │
└──────────────────────────────────────────────────┘
```

---

## Audio Path (Real-Time Critical)

### Two-Stage Design

The audio callback is deliberately minimal. It does **one thing only**:

```cpp
// OBS audio callback — runs on obs_audio_thread
void on_audio(obs_source_t*, const audio_data* data, bool muted, void* ctx)
{
    auto* self = static_cast<PluginContext*>(ctx);
    if (muted) return;

    AudioFrame frame = interleave(data);  // stack — no heap
    if (!self->spsc_.try_push(frame)) {
        self->drop_count_.fetch_add(1, std::memory_order_relaxed);
    }
}
```

**What the callback must NOT do:**
- Allocate heap memory
- Lock a mutex
- Call any Windows API
- Signal events
- Access shared memory
- Contact the driver
- Block for any reason

The IPC thread (background, low-priority) owns all Windows API interaction:
1. Drains `SpscRingBuffer` via `try_pop`
2. Writes `AudioSlot` to MMF ring buffer
3. Signals `OBSVirtualMicDataReady` event (auto-reset)
4. Monitors driver heartbeat

### IPC Thread Wake Strategy

The IPC thread uses `WaitForSingleObject(shutdown_event_, 1)` — wakes every 1ms or on shutdown signal. This provides:
- Max 1ms IPC scheduling latency (within 10ms budget)
- Clean shutdown without spinning
- No Windows API calls from the audio callback

---

## Ring Buffer

### SpscRingBuffer (user mode, hot path)

- Concrete template: `SpscRingBuffer<AudioFrame, 16>`
- No virtual dispatch, no vtable — fully inlined by compiler
- Capacity must be power of 2 (mask-based index arithmetic)
- `write_pos_` and `read_pos_` on separate 64-byte cache lines
- Memory ordering: `release` on store, `acquire` on cross-thread load
- `seq_cst` avoided — unnecessary on x86 TSO, measurable overhead at 48kHz

### MMF Ring Buffer (kernel boundary)

- `volatile LONG` + `InterlockedXxx` (kernel-safe, no `std::atomic`)
- Layout in `SharedMemoryLayout.h`: Header (64B) + Control (64B) + Data
- 64 slots × 8208 bytes = ~512 KB MMF total
- At 48kHz/1024 samples: ~1.3 seconds of headroom

---

## IPC Protocol

### Connection Handshake

1. Plugin creates MMF (`CreateFileMapping`, name `Local\OBSVirtualMicSharedMem`)
2. Plugin creates event (`CreateEvent`, name `Local\OBSVirtualMicDataReady`)
3. Plugin writes `SharedMemoryHeader` (magic, version, format)
4. Plugin opens driver device (`CreateFile`, `\\.\OBSVirtualMic`)
5. Plugin sends `kIoctlConnect` (no payload; driver opens MMF by name)
6. Driver validates magic + protocol version → returns `IpcConnectResponse`
7. On mismatch: both sides log error, plugin shows disconnected state in UI

### Protocol Versioning

`kProtocolVersion` in `SharedMemoryLayout.h` is the single version number checked by both sides. A mismatch means a stale driver or plugin — refuse connection, log clearly.

---

## Shared Header Strategy

`shared/include/obs_virtual_mic/` headers are included by:
- OBS plugin (C++20 user mode)
- Driver (restricted C++, kernel mode)
- Unit tests (C++20, no OBS/WDK dependency)

**Rules for headers in `shared/`:**
- No STL containers (kernel cannot use them)
- No exceptions
- No virtual functions
- No dynamic allocation
- `#pragma pack` on all structs that cross the kernel boundary
- `inline constexpr` for constants (C-compatible via `#define` fallback where needed)

---

## Threading Model

| Thread | Owner | May Block? | May Alloc? | Notes |
|--------|-------|------------|------------|-------|
| OBS Audio Thread | libobs | **NO** | **NO** | SPSC push only |
| OBS UI Thread | Qt | Yes | Yes | Dock updates, settings |
| IPC Thread | plugin | Yes (1ms max) | Yes (init only) | Drains SPSC, writes MMF, signals driver |
| Driver Worker Thread | kernel | Yes | No | `PASSIVE_LEVEL` (`ObsvmWorkerThread`), wakes on event, triggers pin processing |
| Driver IRP Handler | kernel | Yes | Paged pool only | `PASSIVE_LEVEL`, handles connection IOCTLs, maps memory |

Resource ownership:
- `SpscRingBuffer`: written by Audio Thread, read by IPC Thread
- MMF region: written by IPC Thread, read by Driver Worker Thread
- `drop_count_`: written by Audio Thread (atomic), read by UI Thread

---

## Driver Architecture

- Driver type: **AVStream** virtual capture device
- Exposes: `KSCATEGORY_CAPTURE` endpoint with `KSPIN_DATAFLOW_OUT`
- Format: Advertises both **PCM16** (`KSDATAFORMAT_SUBTYPE_PCM` 16-bit integer, the default) and **IEEE float32** (`KSDATAFORMAT_SUBTYPE_IEEE_FLOAT` 32-bit float). Converts float32 data from the MMF to PCM16 on the fly when PCM16 is selected by the OS.
- Endpoint name: `"Microphone (OBS Virtual Mic)"` (configured via `PKEY_Device_FriendlyName` registry property under `FxProperties` in the INF)
- Synchronization: software clock (`KSINTERFACE_STANDARD_STREAMING`)

Driver callbacks & flow:
- `DriverEntry` → registers AVStream driver (`KsInitializeDriver`) and creates IPC control device
- `ObsvmDeviceAdd` → stores the KS device reference
- Connection Handshake (via connect IOCTL) → maps MMF (`ZwOpenSection` + `MmMapViewInSystemSpace`), opens events, and spawns the driver worker thread (`ObsvmWorkerThread`)
- Driver Worker Thread → waits on `DataReadyEvent` (and stop event) in a loop, calling `KsPinAttemptProcessing` when signaled
- Pin Process (`ObsvmPinProcess`) → reads slots from MMF (`ObsvmTryReadSlot`), copies to carry buffer (performing format conversion if necessary), and fills the KS stream buffers

---

## Signing Strategy

| Environment | Method |
|-------------|--------|
| Development | Test signing (`bcdedit /set testsigning on`) |
| CI (shared tests) | No driver build — GitHub-hosted runners |
| CI (driver) | Self-hosted runner with WDK + test cert |
| Release | EV code signing certificate (purchased) |

---

## Performance Targets

| Metric | Target |
|--------|--------|
| End-to-end latency | < 10ms |
| Audio callback duration | < 100µs |
| IPC thread wake latency | < 1ms |
| MMF write per frame | < 50µs |
| CPU usage (idle plugin) | < 0.1% |
| Dropped frames (stable) | 0 |

---

## Architectural Decisions Log

### ADR-001: Two-Stage Audio Path
**Decision:** Audio callback → SPSC → IPC thread → MMF → Driver  
**Rejected:** Callback writes directly to MMF  
**Reason:** MMF writes involve cache invalidation across process/kernel boundaries. On high-load systems these can spike. SPSC push is O(1) with no OS involvement. IPC thread absorbs jitter.

### ADR-002: Concrete Template Ring Buffer
**Decision:** `SpscRingBuffer<T, N>` concrete template, no virtual interface  
**Rejected:** `IRingBuffer` abstract interface  
**Reason:** Virtual dispatch on the audio callback path adds vtable cache misses. One implementation of SPSC ring buffer exists in this codebase. Abstraction provides no benefit and measurable cost.

### ADR-003: acquire/release Memory Ordering
**Decision:** `memory_order_release` on write_pos store; `memory_order_acquire` on cross-thread loads  
**Rejected:** `memory_order_seq_cst` throughout  
**Reason:** SPSC has a single producer and single consumer. seq_cst adds a full memory fence (MFENCE on x86) on every store. With 48kHz callbacks this is measurable. acquire/release is provably correct for SPSC and sufficient.

### ADR-004: AVStream Driver
**Decision:** AVStream (KS-based) virtual capture filter  
**Rejected:** PortCls miniport  
**Reason:** PortCls is for hardware audio adapters. AVStream is the correct framework for virtual/software capture devices. All major virtual audio products (VB-CABLE, NVIDIA RTX Voice) use AVStream or its COM wrappers.

### ADR-005: MMF Naming with Local\ Prefix
**Decision:** `Local\OBSVirtualMicSharedMem` (session-local)  
**Rejected:** `Global\` prefix  
**Reason:** `Global\` requires `SeCreateGlobalPrivilege`. `Local\` works per desktop session, which is always the correct scope for a microphone driver (one user, one OBS instance). Avoids privilege issues.

### ADR-006: OBS 31+ Minimum
**Decision:** Require OBS Studio 31.0+  
**Reason:** OBS 30.x introduced breaking plugin API changes. Targeting 31+ ensures a stable, modern API surface. OBS 31 is widely adopted by the streaming community.
