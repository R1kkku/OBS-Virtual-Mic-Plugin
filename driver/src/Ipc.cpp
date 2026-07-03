/*
 * driver/src/Ipc.cpp
 *
 * IPC control device: handles plugin ↔ driver IOCTLs.
 *
 * Device lifetime:
 *   Created in DriverEntry via ObsvmIpcCreateDevice().
 *   Destroyed in DriverUnload via ObsvmIpcDestroyDevice().
 *
 * IOCTL_OBSVM_CONNECT flow:
 *   1. Get session ID from requesting IRP (IoGetRequestorSessionId).
 *   2. Build NT object paths from session ID.
 *   3. Open the MMF section object (ZwOpenSection → ObReferenceObjectByHandle).
 *   4. Map section into kernel space (MmMapViewInSystemSpace).
 *   5. Validate OBSVM_SHARED_HEADER (magic, protocol version, format).
 *   6. Open data-ready event (ZwOpenEvent → ObReferenceObjectByHandle).
 *   7. Create worker thread (PsCreateSystemThread → ObsvmWorkerThread).
 *   8. Store all handles/pointers in g_Ctx. Set state = Connected.
 *   9. Return OBSVM_CONNECT_RESPONSE to plugin.
 *
 * Worker thread:
 *   Waits on DataReadyEvent (up to 5ms timeout).
 *   When signaled, calls KsPinAttemptProcessing if pin is running.
 *   Exits cleanly when ThreadStop is set and ThreadStopEvent is signaled.
 *
 * IOCTL_OBSVM_DISCONNECT flow:
 *   1. Signal ThreadStopEvent, join worker thread.
 *   2. Unmap MMF, dereference section object.
 *   3. Dereference event object, close handles.
 *   4. Set state = Disconnected.
 *
 * Object namespace notes:
 *   Plugin creates MMF/event with L"Local\\Foo" prefix.
 *   NT path (session > 0): L"\\Sessions\\N\\BaseNamedObjects\\Foo"
 *   NT path (session 0):   L"\\BaseNamedObjects\\Foo"
 *   IoGetRequestorSessionId() returns the correct session ID from the IRP.
 */

#include "ObsvmDriver.h"

#include <ntstrsafe.h>  /* RtlStringCchPrintfW */

static PDRIVER_DISPATCH g_OriginalCreateDispatch;
static PDRIVER_DISPATCH g_OriginalCloseDispatch;
static PDRIVER_DISPATCH g_OriginalCleanupDispatch;
static PDRIVER_DISPATCH g_OriginalDeviceControlDispatch;

static NTSTATUS
ForwardOrFail(
    _In_opt_ PDRIVER_DISPATCH Dispatch,
    _In_     PDEVICE_OBJECT   Dev,
    _In_     PIRP             Irp
)
{
    if (Dispatch)
    {
        return Dispatch(Dev, Irp);
    }

    Irp->IoStatus.Status      = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

/* ── IRP dispatch ─────────────────────────────────────────────────────────────── */

static NTSTATUS IpcDispatchCreate(_In_ PDEVICE_OBJECT Dev, _In_ PIRP Irp)
{
    if (Dev != g_Ctx.IpcDevice)
    {
        return ForwardOrFail(g_OriginalCreateDispatch, Dev, Irp);
    }

    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS IpcDispatchClose(_In_ PDEVICE_OBJECT Dev, _In_ PIRP Irp)
{
    if (Dev != g_Ctx.IpcDevice)
    {
        return ForwardOrFail(g_OriginalCloseDispatch, Dev, Irp);
    }

    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS IpcDispatchCleanup(_In_ PDEVICE_OBJECT Dev, _In_ PIRP Irp)
{
    if (Dev != g_Ctx.IpcDevice)
    {
        return ForwardOrFail(g_OriginalCleanupDispatch, Dev, Irp);
    }

    UNREFERENCED_PARAMETER(Dev);
    /* If the plugin process dies without calling DISCONNECT, do it here.      */
    KIRQL irql;
    KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
    OBSVM_STATE state = g_Ctx.State;
    KeReleaseSpinLock(&g_Ctx.StateLock, irql);

    if (state == ObsvmStateConnected)
    {
        KdPrint(("[OBSVirtualMic] Plugin handle closed without DISCONNECT — forcing cleanup\n"));
        /* Signal worker to stop */
        g_Ctx.ThreadStop = TRUE;
        KeSetEvent(&g_Ctx.ThreadStopEvent, IO_NO_INCREMENT, FALSE);
        if (g_Ctx.WorkerThread)
        {
            KeWaitForSingleObject(g_Ctx.WorkerThread, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(g_Ctx.WorkerThread);
            g_Ctx.WorkerThread = NULL;
        }
        /* Unmap MMF */
        if (g_Ctx.MmfView)    { MmUnmapViewInSystemSpace(g_Ctx.MmfView); g_Ctx.MmfView = NULL; }
        if (g_Ctx.SectionObject) { ObDereferenceObject(g_Ctx.SectionObject); g_Ctx.SectionObject = NULL; }
        /* Release event */
        if (g_Ctx.DataReadyEvent) { ObDereferenceObject(g_Ctx.DataReadyEvent); g_Ctx.DataReadyEvent = NULL; }
        if (g_Ctx.DataReadyEventHandle) { ZwClose(g_Ctx.DataReadyEventHandle); g_Ctx.DataReadyEventHandle = NULL; }
        /* Update state */
        KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
        g_Ctx.State = ObsvmStateDisconnected;
        g_Ctx.ThreadStop = FALSE;
        KeClearEvent(&g_Ctx.ThreadStopEvent);
        KeReleaseSpinLock(&g_Ctx.StateLock, irql);
    }

    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* ── Worker thread ────────────────────────────────────────────────────────────── */
/*
 * Runs at PASSIVE_LEVEL. Wakes on DataReadyEvent or 5ms timeout.
 * When woken, calls KsPinAttemptProcessing if pin is in KSSTATE_RUN.
 * KsPinAttemptProcessing is safe at PASSIVE_LEVEL.
 */
static VOID
ObsvmWorkerThread(
    _In_ PVOID Context
)
{
    UNREFERENCED_PARAMETER(Context);

    /* 5 ms timeout in 100-ns units (negative = relative) */
    LARGE_INTEGER timeout;
    timeout.QuadPart = -50000LL;

    /* Array of objects to wait on: [0]=stop event, [1]=data-ready event      */
    PVOID waitObjects[2];
    waitObjects[0] = &g_Ctx.ThreadStopEvent;
    waitObjects[1] = g_Ctx.DataReadyEvent;

    ULONG objectCount = g_Ctx.DataReadyEvent ? 2u : 1u;

    KdPrint(("[OBSVirtualMic] Worker thread started (waitObjects=%u)\n", objectCount));

    for (;;)
    {
        NTSTATUS ws = KeWaitForMultipleObjects(
            objectCount,
            waitObjects,
            WaitAny,
            Executive,
            KernelMode,
            FALSE,
            &timeout,
            NULL);

        /* Index 0 (stop event) or STATUS_TIMEOUT → check stop flag            */
        if (ws == STATUS_WAIT_0 || g_Ctx.ThreadStop)
        {
            KdPrint(("[OBSVirtualMic] Worker thread exiting\n"));
            break;
        }

        /* Index 1 (data-ready) or timeout — attempt pin processing            */
        KIRQL irql;
        KeAcquireSpinLock(&g_Ctx.AudioPinLock, &irql);
        PKSPIN pin = g_Ctx.AudioPin;
        KeReleaseSpinLock(&g_Ctx.AudioPinLock, irql);

        if (pin)
        {
            /* FALSE = synchronous (we're at PASSIVE_LEVEL — safe)             */
            KsPinAttemptProcessing(pin, FALSE);
        }
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ── IOCTL helpers ────────────────────────────────────────────────────────────── */

static VOID
CompleteIoctlWithResponse(
    _In_ PIRP  Irp,
    _In_ ULONG Status,       /* OBSVM_ERR_* */
    _In_ ULONG ProtocolVer,
    _In_ ULONG DriverVer
)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;

    if (outLen >= sizeof(OBSVM_CONNECT_RESPONSE))
    {
        POBSVM_CONNECT_RESPONSE resp = (POBSVM_CONNECT_RESPONSE)Irp->AssociatedIrp.SystemBuffer;
        resp->Status          = Status;
        resp->ProtocolVersion = ProtocolVer;
        resp->DriverVersion   = DriverVer;
        resp->Reserved        = 0;
        Irp->IoStatus.Information = sizeof(OBSVM_CONNECT_RESPONSE);
    }
    else
    {
        Irp->IoStatus.Information = 0;
    }

    Irp->IoStatus.Status = (Status == OBSVM_ERR_SUCCESS)
        ? STATUS_SUCCESS
        : STATUS_UNSUCCESSFUL;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

/* ── IOCTL_OBSVM_CONNECT ──────────────────────────────────────────────────────── */

static NTSTATUS
HandleConnect(
    _In_ PIRP Irp
)
{
    /* Already connected? */
    KIRQL irql;
    KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
    OBSVM_STATE state = g_Ctx.State;
    KeReleaseSpinLock(&g_Ctx.StateLock, irql);

    if (state != ObsvmStateDisconnected)
    {
        KdPrint(("[OBSVirtualMic] CONNECT rejected — already connected\n"));
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_ALREADY_CONNECTED,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return STATUS_UNSUCCESSFUL;
    }

    NTSTATUS status;
    ULONG    sessionId = 0;

    /* ── Get session ID ────────────────────────────────────────────────────── */
    status = IoGetRequestorSessionId(Irp, &sessionId);
    if (!NT_SUCCESS(status)) sessionId = 0; /* fallback: session 0            */
    g_Ctx.SessionId = sessionId;

    /* ── Build NT object paths ─────────────────────────────────────────────── */
    WCHAR mmfPath[256]  = {0};
    WCHAR evtPath[256]  = {0};

    if (sessionId == 0)
    {
        RtlStringCchPrintfW(mmfPath, ARRAYSIZE(mmfPath),
            L"\\BaseNamedObjects\\%s", OBSVM_MMF_BASENAME);
        RtlStringCchPrintfW(evtPath, ARRAYSIZE(evtPath),
            L"\\BaseNamedObjects\\%s", OBSVM_EVENT_BASENAME);
    }
    else
    {
        RtlStringCchPrintfW(mmfPath, ARRAYSIZE(mmfPath),
            L"\\Sessions\\%lu\\BaseNamedObjects\\%s", sessionId, OBSVM_MMF_BASENAME);
        RtlStringCchPrintfW(evtPath, ARRAYSIZE(evtPath),
            L"\\Sessions\\%lu\\BaseNamedObjects\\%s", sessionId, OBSVM_EVENT_BASENAME);
    }

    KdPrint(("[OBSVirtualMic] CONNECT: session=%lu mmf=%ws\n", sessionId, mmfPath));

    /* ── Open MMF section ───────────────────────────────────────────────────── */
    UNICODE_STRING      mmfName;
    OBJECT_ATTRIBUTES   oa;
    HANDLE              sectionHandle = NULL;
    PVOID               sectionObject = NULL;
    PVOID               mmfView       = NULL;

    RtlInitUnicodeString(&mmfName, mmfPath);
    InitializeObjectAttributes(&oa, &mmfName,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    status = ZwOpenSection(&sectionHandle,
        SECTION_MAP_READ | SECTION_MAP_WRITE, &oa);
    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] ZwOpenSection failed: 0x%08X\n", status));
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_MMF_OPEN_FAILED,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return status;
    }

    /* Get section object pointer (needed for MmMapViewInSystemSpace)          */
    status = ObReferenceObjectByHandle(sectionHandle,
        SECTION_MAP_READ | SECTION_MAP_WRITE,
        *MmSectionObjectType,
        KernelMode,
        &sectionObject,
        NULL);
    ZwClose(sectionHandle);  /* Close handle; keep object reference            */

    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] ObReferenceObjectByHandle(section) failed: 0x%08X\n", status));
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_MMF_OPEN_FAILED,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return status;
    }

    /* Map into kernel system space (works regardless of current process ctx)  */
    SIZE_T viewSize = 0;
    status = MmMapViewInSystemSpace(sectionObject, &mmfView, &viewSize);
    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] MmMapViewInSystemSpace failed: 0x%08X\n", status));
        ObDereferenceObject(sectionObject);
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_MMF_OPEN_FAILED,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return status;
    }

    /* ── Validate shared memory header ─────────────────────────────────────── */
    POBSVM_SHARED_HEADER hdr = OBSVM_HDR(mmfView);

    if (hdr->Magic != OBSVM_MAGIC)
    {
        KdPrint(("[OBSVirtualMic] Bad magic: 0x%08X\n", hdr->Magic));
        MmUnmapViewInSystemSpace(mmfView);
        ObDereferenceObject(sectionObject);
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_BAD_MAGIC,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return STATUS_UNSUCCESSFUL;
    }

    if (hdr->ProtocolVersion != OBSVM_PROTOCOL_VERSION)
    {
        KdPrint(("[OBSVirtualMic] Protocol mismatch: plugin=%u driver=%u\n",
            hdr->ProtocolVersion, OBSVM_PROTOCOL_VERSION));
        MmUnmapViewInSystemSpace(mmfView);
        ObDereferenceObject(sectionObject);
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_VERSION_MISMATCH,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return STATUS_UNSUCCESSFUL;
    }

    if (hdr->SampleRate != OBSVM_SAMPLE_RATE || hdr->Channels != OBSVM_CHANNELS)
    {
        KdPrint(("[OBSVirtualMic] Format mismatch: %u Hz / %u ch\n",
            hdr->SampleRate, hdr->Channels));
        MmUnmapViewInSystemSpace(mmfView);
        ObDereferenceObject(sectionObject);
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_INVALID_FORMAT,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return STATUS_UNSUCCESSFUL;
    }

    /* ── Open data-ready event ──────────────────────────────────────────────── */
    UNICODE_STRING evtName;
    HANDLE         evtHandle  = NULL;
    PKEVENT        evtObject  = NULL;

    RtlInitUnicodeString(&evtName, evtPath);
    InitializeObjectAttributes(&oa, &evtName,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    status = ZwOpenEvent(&evtHandle, EVENT_ALL_ACCESS, &oa);
    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] ZwOpenEvent failed: 0x%08X\n", status));
        MmUnmapViewInSystemSpace(mmfView);
        ObDereferenceObject(sectionObject);
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_EVENT_OPEN_FAILED,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return status;
    }

    status = ObReferenceObjectByHandle(evtHandle,
        EVENT_ALL_ACCESS, *ExEventObjectType, KernelMode, (PVOID*)&evtObject, NULL);
    ZwClose(evtHandle);

    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] ObReferenceObjectByHandle(event) failed: 0x%08X\n", status));
        MmUnmapViewInSystemSpace(mmfView);
        ObDereferenceObject(sectionObject);
        CompleteIoctlWithResponse(Irp, OBSVM_ERR_EVENT_OPEN_FAILED,
                                  OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
        return status;
    }

    /* ── Commit to g_Ctx ─────────────────────────────────────────────────────── */
    KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
    g_Ctx.MmfView         = mmfView;
    g_Ctx.SectionObject   = sectionObject;
    g_Ctx.DataReadyEvent  = evtObject;
    g_Ctx.State           = ObsvmStateConnected;
    KeReleaseSpinLock(&g_Ctx.StateLock, irql);

    /* ── Start worker thread ─────────────────────────────────────────────────── */
    g_Ctx.ThreadStop = FALSE;
    KeClearEvent(&g_Ctx.ThreadStopEvent);

    HANDLE threadHandle = NULL;
    status = PsCreateSystemThread(
        &threadHandle,
        THREAD_ALL_ACCESS,
        NULL,        /* ObjectAttributes */
        NULL,        /* ProcessHandle: system process */
        NULL,        /* ClientId */
        ObsvmWorkerThread,
        NULL);

    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] PsCreateSystemThread failed: 0x%08X\n", status));
        /* Non-fatal — audio will use 5ms timeout fallback in pin process       */
    }
    else
    {
        /* Get thread object for join in disconnect */
        ObReferenceObjectByHandle(threadHandle, THREAD_ALL_ACCESS,
            *PsThreadType, KernelMode, (PVOID*)&g_Ctx.WorkerThread, NULL);
        ZwClose(threadHandle);
    }

    KdPrint(("[OBSVirtualMic] Connected. MMF=%p viewSize=%zu\n", mmfView, viewSize));

    CompleteIoctlWithResponse(Irp, OBSVM_ERR_SUCCESS,
                              OBSVM_PROTOCOL_VERSION, OBSVM_DRIVER_VERSION);
    return STATUS_SUCCESS;
}

/* ── IOCTL_OBSVM_DISCONNECT ───────────────────────────────────────────────────── */

static NTSTATUS
HandleDisconnect(
    _In_ PIRP Irp
)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
    OBSVM_STATE state = g_Ctx.State;
    if (state == ObsvmStateConnected) g_Ctx.State = ObsvmStateDisconnecting;
    KeReleaseSpinLock(&g_Ctx.StateLock, irql);

    if (state != ObsvmStateConnected)
    {
        Irp->IoStatus.Status      = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    /* Stop worker thread */
    g_Ctx.ThreadStop = TRUE;
    KeSetEvent(&g_Ctx.ThreadStopEvent, IO_NO_INCREMENT, FALSE);
    if (g_Ctx.WorkerThread)
    {
        KeWaitForSingleObject(g_Ctx.WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_Ctx.WorkerThread);
        g_Ctx.WorkerThread = NULL;
    }

    /* Unmap and release section */
    if (g_Ctx.MmfView)      { MmUnmapViewInSystemSpace(g_Ctx.MmfView); g_Ctx.MmfView = NULL; }
    if (g_Ctx.SectionObject){ ObDereferenceObject(g_Ctx.SectionObject); g_Ctx.SectionObject = NULL; }

    /* Release event */
    if (g_Ctx.DataReadyEvent){ ObDereferenceObject(g_Ctx.DataReadyEvent); g_Ctx.DataReadyEvent = NULL; }

    KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
    g_Ctx.State      = ObsvmStateDisconnected;
    g_Ctx.ThreadStop = FALSE;
    KeClearEvent(&g_Ctx.ThreadStopEvent);
    KeReleaseSpinLock(&g_Ctx.StateLock, irql);

    KdPrint(("[OBSVirtualMic] Disconnected\n"));

    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* ── IOCTL_OBSVM_GET_STATUS ───────────────────────────────────────────────────── */

static NTSTATUS
HandleGetStatus(
    _In_ PIRP Irp
)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    if (stack->Parameters.DeviceIoControl.OutputBufferLength
            < sizeof(OBSVM_STATUS_RESPONSE))
    {
        Irp->IoStatus.Status      = STATUS_BUFFER_TOO_SMALL;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_BUFFER_TOO_SMALL;
    }

    KIRQL irql;
    KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
    OBSVM_STATE state   = g_Ctx.State;
    PVOID       mmfView = g_Ctx.MmfView;
    KeReleaseSpinLock(&g_Ctx.StateLock, irql);

    POBSVM_STATUS_RESPONSE resp =
        (POBSVM_STATUS_RESPONSE)Irp->AssociatedIrp.SystemBuffer;

    RtlZeroMemory(resp, sizeof(*resp));
    resp->Connected      = (state == ObsvmStateConnected) ? 1u : 0u;
    resp->FramesReceived = (ULONG)InterlockedCompareExchange(&g_Ctx.FramesRead, 0, 0);
    resp->FramesDropped  = (ULONG)InterlockedCompareExchange(&g_Ctx.FramesUnderrun, 0, 0);
    resp->LastFrameQpc   = g_Ctx.LastFrameQpc;

    if (mmfView)
    {
        POBSVM_RING_CONTROL ctrl = OBSVM_CTRL(mmfView);
        LONG wr = InterlockedCompareExchange(&ctrl->WritePos, 0, 0);
        LONG rd = InterlockedCompareExchange(&ctrl->ReadPos,  0, 0);
        ULONG used = (ULONG)(wr - rd);
        resp->BufferFillPct = (used * 100u) / OBSVM_MMF_SLOT_COUNT;
    }

    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = sizeof(OBSVM_STATUS_RESPONSE);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* ── Main IOCTL dispatch ─────────────────────────────────────────────────────── */

static NTSTATUS
IpcDispatchControl(
    _In_ PDEVICE_OBJECT Dev,
    _In_ PIRP           Irp
)
{
    if (Dev != g_Ctx.IpcDevice)
    {
        return ForwardOrFail(g_OriginalDeviceControlDispatch, Dev, Irp);
    }

    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;

    switch (code)
    {
        case IOCTL_OBSVM_CONNECT:    return HandleConnect(Irp);
        case IOCTL_OBSVM_DISCONNECT: return HandleDisconnect(Irp);
        case IOCTL_OBSVM_GET_STATUS: return HandleGetStatus(Irp);
        default:
            Irp->IoStatus.Status      = STATUS_INVALID_DEVICE_REQUEST;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_INVALID_DEVICE_REQUEST;
    }
}

/* ── Device creation / destruction ──────────────────────────────────────────── */

NTSTATUS
ObsvmIpcCreateDevice(
    _In_ PDRIVER_OBJECT DriverObject
)
{
    static const WCHAR k_DeviceName[] = L"\\Device\\OBSVirtualMic";
    static const WCHAR k_SymLink[]    = L"\\DosDevices\\OBSVirtualMic";

    RtlInitUnicodeString(&g_Ctx.IpcDeviceName, k_DeviceName);
    RtlInitUnicodeString(&g_Ctx.IpcSymLink,    k_SymLink);

    NTSTATUS status = IoCreateDevice(
        DriverObject,
        0,                              /* no device extension needed           */
        &g_Ctx.IpcDeviceName,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,                          /* not exclusive                        */
        &g_Ctx.IpcDevice);

    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] IoCreateDevice failed: 0x%08X\n", status));
        return status;
    }

    status = IoCreateSymbolicLink(&g_Ctx.IpcSymLink, &g_Ctx.IpcDeviceName);
    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] IoCreateSymbolicLink failed: 0x%08X\n", status));
        IoDeleteDevice(g_Ctx.IpcDevice);
        g_Ctx.IpcDevice = NULL;
        return status;
    }

    /* Chain AVStream dispatch for KS devices; handle only our IPC device here. */
    g_OriginalCreateDispatch        = DriverObject->MajorFunction[IRP_MJ_CREATE];
    g_OriginalCloseDispatch         = DriverObject->MajorFunction[IRP_MJ_CLOSE];
    g_OriginalCleanupDispatch       = DriverObject->MajorFunction[IRP_MJ_CLEANUP];
    g_OriginalDeviceControlDispatch = DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL];

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = IpcDispatchCreate;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = IpcDispatchClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = IpcDispatchCleanup;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = IpcDispatchControl;

    /* Buffered I/O: SystemBuffer used for input and output                     */
    g_Ctx.IpcDevice->Flags |= DO_BUFFERED_IO;
    g_Ctx.IpcDevice->Flags &= ~DO_DEVICE_INITIALIZING;

    KdPrint(("[OBSVirtualMic] IPC device created: %ws → %ws\n", k_SymLink, k_DeviceName));
    return STATUS_SUCCESS;
}

VOID
ObsvmIpcDestroyDevice(VOID)
{
    if (g_Ctx.IpcDevice)
    {
        IoDeleteSymbolicLink(&g_Ctx.IpcSymLink);
        IoDeleteDevice(g_Ctx.IpcDevice);
        g_Ctx.IpcDevice = NULL;
        KdPrint(("[OBSVirtualMic] IPC device destroyed\n"));
    }
}
