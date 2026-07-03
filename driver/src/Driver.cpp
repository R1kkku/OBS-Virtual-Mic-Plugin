/*
 * driver/src/Driver.cpp
 *
 * DriverEntry and DriverUnload.
 *
 * DriverEntry:
 *   1. Call KsInitializeDriver — registers the KS audio filter with AVStream.
 *   2. Create the IPC control device (\Device\OBSVirtualMic) via ObsvmIpcCreateDevice.
 *   3. Initialize the global context spinlocks and stop event.
 *
 * DriverUnload:
 *   1. Destroy the IPC device and symbolic link.
 *   2. KsInitializeDriver does not provide an "unload" callback — AVStream
 *      handles PnP removal. We only clean up the non-KS IPC device here.
 *
 * Thread safety:
 *   DriverEntry runs once at PASSIVE_LEVEL before any other driver code.
 *   DriverUnload runs once at PASSIVE_LEVEL after all IRPs are completed.
 */

#include <initguid.h>
#include "ObsvmDriver.h"
#include "Descriptors.h"

/* ── Global singleton context ────────────────────────────────────────────────── */
/* POD — zero-initialized by the kernel before DriverEntry is called.           */
OBSVM_DRIVER_CONTEXT g_Ctx;

/* ── Forward declaration of unload ──────────────────────────────────────────── */
static VOID ObsvmDriverUnloadImpl(_In_ PDRIVER_OBJECT DriverObject);

/* ── DriverEntry ─────────────────────────────────────────────────────────────── */

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    NTSTATUS status;

    /* Initialize synchronization objects (POD zero-init is not sufficient).   */
    KeInitializeSpinLock(&g_Ctx.StateLock);
    KeInitializeSpinLock(&g_Ctx.AudioPinLock);
    KeInitializeEvent(&g_Ctx.ThreadStopEvent, NotificationEvent, FALSE);

    /* Register with AVStream. This sets DriverObject->DriverExtension->...    *
     * and hooks into the PnP/Power IRPs. The s_DeviceDescriptor describes our  *
     * KS filter factory; AVStream creates a filter factory object when a        *
     * matching device node is started by PnP.                                   */
    status = KsInitializeDriver(DriverObject, RegistryPath, &s_DeviceDescriptor);
    if (!NT_SUCCESS(status))
    {
        /* KsInitializeDriver failure is fatal.                                 */
        KdPrint(("[OBSVirtualMic] KsInitializeDriver failed: 0x%08X\n", status));
        return status;
    }

    /* Create the IPC control device for plugin IOCTL communication.            *
     * This is a standalone device object, separate from the KS device.         *
     * The plugin opens \\.\OBSVirtualMic via CreateFile to send IOCTLs.        */
    status = ObsvmIpcCreateDevice(DriverObject);
    if (!NT_SUCCESS(status))
    {
        KdPrint(("[OBSVirtualMic] IPC device creation failed: 0x%08X\n", status));
        /* Non-fatal for the KS audio path, but plugin connectivity will fail.  */
        /* Fall through — KS device still works for enumeration.                */
    }

    /* Hook unload — AVStream replaces DriverUnload; chain to ours.             *
     * NOTE: With KsInitializeDriver, the unload callback in KSDEVICE_DISPATCH  *
     * handles KS teardown. We only need our hook for the non-KS IPC device.    */
    DriverObject->DriverUnload = ObsvmDriverUnloadImpl;

    KdPrint(("[OBSVirtualMic] Driver loaded. Version=%u.%u Protocol=%u\n",
        OBSVM_DRIVER_VERSION >> 16,
        OBSVM_DRIVER_VERSION & 0xFFFF,
        OBSVM_PROTOCOL_VERSION));

    return STATUS_SUCCESS;
}

/* ── DriverUnload ────────────────────────────────────────────────────────────── */

static VOID
ObsvmDriverUnloadImpl(
    _In_ PDRIVER_OBJECT DriverObject
)
{
    UNREFERENCED_PARAMETER(DriverObject);

    KdPrint(("[OBSVirtualMic] DriverUnload\n"));

    /* Destroy IPC device and symbolic link.                                    */
    ObsvmIpcDestroyDevice();

    /* KS device teardown handled by AVStream via PnP Remove IRP.              */
}
