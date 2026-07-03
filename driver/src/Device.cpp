/*
 * driver/src/Device.cpp
 *
 * KS device (AVStream) add/start/stop/remove callbacks.
 *
 * The KS device is a separate entity from the IPC control device.
 * It is enumerated by PnP (Root\OBSVirtualMic node) and managed by AVStream.
 *
 * Device object lifetime:
 *   Add    — PnP adds the device node. KsDevice is stored in g_Ctx.
 *   Start  — PnP starts the device. AVStream owns the KS filter factory.
 *   Stop   — PnP stops the device (power management, driver update, etc.).
 *   Remove — PnP removes the device node. Final cleanup.
 */

#include "ObsvmDriver.h"
#include "Descriptors.h"

NTSTATUS
ObsvmDeviceAdd(
    _In_ PKSDEVICE Device
)
{
    g_Ctx.KsDevice = Device;
    KdPrint(("[OBSVirtualMic] DeviceAdd: FDO=%p\n", Device->FunctionalDeviceObject));
    return STATUS_SUCCESS;
}

NTSTATUS
ObsvmDeviceStart(
    _In_ PKSDEVICE                    Device,
    _In_ PIRP                         Irp,
    _In_opt_ PCM_RESOURCE_LIST        TranslatedResourceList,
    _In_opt_ PCM_RESOURCE_LIST        UntranslatedResourceList
)
{
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(TranslatedResourceList);
    UNREFERENCED_PARAMETER(UntranslatedResourceList);

    /*
     * KsInitializeDriver consumes s_DeviceDescriptor and creates the filter
     * factory from Descriptors.h. Creating a second factory here exposes
     * duplicate KS interfaces for the same Root\OBSVirtualMic device, which
     * can confuse endpoint discovery.
     */
    UNREFERENCED_PARAMETER(Device);
    KdPrint(("[OBSVirtualMic] DeviceStart\n"));
    return STATUS_SUCCESS;
}

VOID
ObsvmDeviceStop(
    _In_ PKSDEVICE Device,
    _In_ PIRP      Irp
)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Irp);
    KdPrint(("[OBSVirtualMic] DeviceStop\n"));
}

VOID
ObsvmDeviceRemove(
    _In_ PKSDEVICE Device,
    _In_ PIRP      Irp
)
{
    UNREFERENCED_PARAMETER(Irp);
    if (Device == g_Ctx.KsDevice) g_Ctx.KsDevice = NULL;
    KdPrint(("[OBSVirtualMic] DeviceRemove\n"));
}
