/*
 * driver/src/ObsvmDriver.h
 *
 * Shared types and global driver context for OBS Virtual Mic.
 * Included by Driver.cpp, Ipc.cpp, Device.cpp, Pin.cpp.
 *
 * Memory model:
 *   g_Ctx is a POD global — zero-initialized by the kernel loader.
 *   No C++ constructors. Explicit init in DriverEntry / cleanup in DriverUnload.
 *
 * IRQL constraints documented per member.
 */
#pragma once

#include <ntifs.h>
#include <wdm.h>

#ifndef WINAPI
#define WINAPI __stdcall
#endif

#ifndef CALLBACK
#define CALLBACK __stdcall
#endif

#ifndef BYTE
typedef unsigned char BYTE;
#endif

#ifndef WORD
typedef unsigned short WORD;
#endif

#ifndef DWORD
typedef unsigned long DWORD;
#endif

#ifndef UINT
typedef unsigned int UINT;
#endif

#ifndef FLOAT
typedef float FLOAT;
#endif

#ifndef BOOL
typedef int BOOL;
#endif

#ifndef RECT
typedef struct tagRECT {
    long left;
    long top;
    long right;
    long bottom;
} RECT;
#endif

#ifndef SIZE
typedef struct tagSIZE {
    long cx;
    long cy;
} SIZE;
#endif

#ifndef MAX_PATH
#define MAX_PATH 260
#endif

extern "C" {
    extern POBJECT_TYPE *MmSectionObjectType;
}

#ifndef _INC_MMREG
#define _INC_MMREG
#endif

#ifndef _WAVEFORMATEX_
#define _WAVEFORMATEX_
typedef struct tWAVEFORMATEX {
    WORD  wFormatTag;
    WORD  nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD  nBlockAlign;
    WORD  wBitsPerSample;
    WORD  cbSize;
} WAVEFORMATEX, *PWAVEFORMATEX, *NPWAVEFORMATEX, *LPWAVEFORMATEX;
#endif

#ifndef WAVE_FORMAT_IEEE_FLOAT
#define WAVE_FORMAT_IEEE_FLOAT 0x0003
#endif

#ifndef WAVE_FORMAT_PCM
#define WAVE_FORMAT_PCM 0x0001
#endif

#include <ks.h>
#include <ksmedia.h>

#ifdef STATIC_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
#undef STATIC_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
#endif
#define STATIC_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT 0x0003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71

#include "ObsvmShared.h"

/* ── Connection state ────────────────────────────────────────────────────────── */
typedef enum _OBSVM_STATE
{
    ObsvmStateDisconnected  = 0,
    ObsvmStateConnected     = 1,
    ObsvmStateDisconnecting = 2,
} OBSVM_STATE;

/* ── Per-driver global context (singleton, zero-init by kernel) ─────────────── */
typedef struct _OBSVM_DRIVER_CONTEXT
{
    /*
     * StateLock: spinlock protecting State, MmfView, SectionObject,
     * DataReadyEvent, AudioPin.
     * Held at DISPATCH_LEVEL max.
     */
    KSPIN_LOCK   StateLock;
    OBSVM_STATE  State;          /* protected by StateLock                    */

    /* MMF mapping — NonPagedPool virtual address (safe at DISPATCH_LEVEL)    */
    PVOID        MmfView;        /* NULL when disconnected                    */
    PVOID        SectionObject;  /* ref-counted section object                */

    /* Data-ready event — signaled by plugin IPC thread after writing slots   */
    PKEVENT      DataReadyEvent; /* kernel event object pointer               */
    HANDLE       DataReadyEventHandle; /* kernel handle (OBJ_KERNEL_HANDLE)  */

    /* Worker thread — PASSIVE_LEVEL, waits on DataReadyEvent                 */
    PKTHREAD     WorkerThread;
    BOOLEAN      ThreadStop;     /* set to TRUE before signaling stop event   */
    KEVENT       ThreadStopEvent;/* manual-reset, set to stop worker thread   */

    /*
     * AudioPin — set when the KS capture pin enters KSSTATE_RUN.
     * Protected by AudioPinLock (separate from StateLock to minimize
     * contention in the worker thread hot path).
     */
    KSPIN_LOCK   AudioPinLock;
    PKSPIN       AudioPin;       /* NULL when pin not running                  */

    /* Diagnostics — Interlocked, readable from any IRQL                      */
    LONG         FramesRead;     /* total MMF slots consumed                   */
    LONG         FramesUnderrun; /* slots requested but MMF was empty          */
    ULONGLONG    LastFrameQpc;   /* QPC of last successfully read slot         */

    /* IPC control device (non-KS, for plugin CreateFile/DeviceIoControl)     */
    PDEVICE_OBJECT IpcDevice;
    UNICODE_STRING IpcDeviceName; /* L"\\Device\\OBSVirtualMic"               */
    UNICODE_STRING IpcSymLink;    /* L"\\DosDevices\\OBSVirtualMic"           */

    /* KS device reference (set in DeviceAdd callback)                        */
    PKSDEVICE    KsDevice;

    /* Session ID of connected plugin process (for MMF path construction)     */
    ULONG        SessionId;

} OBSVM_DRIVER_CONTEXT, *POBSVM_DRIVER_CONTEXT;

/* Singleton instance — defined in Driver.cpp */
extern OBSVM_DRIVER_CONTEXT g_Ctx;

/* ── MMF ring buffer consumer (DISPATCH_LEVEL safe) ─────────────────────────── */
/*
 * Tries to pop one slot from the MMF ring buffer into *Out.
 * Returns TRUE on success, FALSE if buffer is empty or view is NULL.
 * Validates protocol_version; skips mismatched frames.
 * IRQL: <= DISPATCH_LEVEL.
 */
static __forceinline BOOLEAN
ObsvmTryReadSlot(
    _In_  PVOID             MmfView,
    _Out_ POBSVM_AUDIO_SLOT Out
)
{
    if (!MmfView) return FALSE;

    POBSVM_RING_CONTROL ctrl = OBSVM_CTRL(MmfView);

    /* Relaxed read of ReadPos — only we (driver) increment it                */
    LONG rd = ctrl->ReadPos;

    /* Acquire: see latest WritePos written by plugin IPC thread              */
    LONG wr = InterlockedCompareExchange(&ctrl->WritePos, 0L, 0L);

    if (rd == wr) return FALSE; /* empty                                      */

    ULONG idx = (ULONG)rd & OBSVM_MMF_SLOT_MASK;
    POBSVM_AUDIO_SLOT src = OBSVM_SLOT(MmfView, idx);

    /* Validate protocol version before copying */
    if (src->ProtocolVersion != OBSVM_PROTOCOL_VERSION)
    {
        /* Skip bad frame: advance ReadPos, count as underrun */
        MemoryBarrier();
        InterlockedIncrement(&ctrl->ReadPos);
        return FALSE;
    }

    RtlCopyMemory(Out, src, sizeof(OBSVM_AUDIO_SLOT));

    /* Release: make ReadPos increment visible to producer */
    MemoryBarrier();
    InterlockedIncrement(&ctrl->ReadPos);
    return TRUE;
}

/* ── Function declarations ──────────────────────────────────────────────────── */

/* Driver.cpp */
DRIVER_INITIALIZE DriverEntry;
DRIVER_UNLOAD     ObsvmDriverUnload;

/* Ipc.cpp */
NTSTATUS ObsvmIpcCreateDevice(_In_ PDRIVER_OBJECT DriverObject);
VOID     ObsvmIpcDestroyDevice(VOID);

/* Device.cpp — KS device dispatch callbacks */
NTSTATUS ObsvmDeviceAdd   (_In_ PKSDEVICE Device);
NTSTATUS ObsvmDeviceStart (_In_ PKSDEVICE Device, _In_ PIRP Irp,
                            _In_opt_ PCM_RESOURCE_LIST TranslatedResourceList,
                            _In_opt_ PCM_RESOURCE_LIST UntranslatedResourceList);
VOID     ObsvmDeviceStop  (_In_ PKSDEVICE Device, _In_ PIRP Irp);
VOID     ObsvmDeviceRemove(_In_ PKSDEVICE Device, _In_ PIRP Irp);

/* Pin.cpp — KS pin dispatch callbacks */
NTSTATUS ObsvmPinCreate (_In_ PKSPIN Pin, _In_ PIRP Irp);
NTSTATUS ObsvmPinClose  (_In_ PKSPIN Pin, _In_ PIRP Irp);
NTSTATUS ObsvmPinProcess(_In_ PKSPIN Pin);
NTSTATUS ObsvmPinSetDataFormat(_In_ PKSPIN Pin,
                                _In_opt_ PKSDATAFORMAT OldFormat,
                                _In_opt_ PKSMULTIPLE_ITEM OldAttributeList,
                                _In_ const KSDATARANGE* DataRange,
                                _In_opt_ const KSATTRIBUTE_LIST* AttributeRange);
NTSTATUS ObsvmPinSetState(_In_ PKSPIN Pin, _In_ KSSTATE ToState,
                           _In_ KSSTATE FromState);
NTSTATUS ObsvmPinConnect (_In_ PKSPIN Pin);
VOID     ObsvmPinDisconnect(_In_ PKSPIN Pin);

/* format intersection handler */
NTSTATUS ObsvmPinIntersect(
    _In_      PVOID       Filter,
    _In_      PIRP        Irp,
    _In_      PKSP_PIN    Pin,
    _In_      PKSDATARANGE CallerDataRange,
    _In_      PKSDATARANGE DescriptorDataRange,
    _In_      ULONG       BufferSize,
    _Out_opt_ PVOID       Data,
    _Out_     PULONG      DataSize
);
