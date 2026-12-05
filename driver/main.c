#include <ntddk.h>
#include <ntstrsafe.h>
#include "spoofer.h"
#include "spoofer_drv.h"

DRIVER_INITIALIZE DriverEntry;
static DRIVER_UNLOAD SpooferUnload;

PDRIVER_OBJECT   g_DriverObject = NULL;
PDEVICE_OBJECT   g_ControlDevice = NULL;

static KSPIN_LOCK    g_ProfileLock;
static SPOOF_PROFILE g_Profile;
static BOOLEAN       g_ProfileValid = FALSE;
static BOOLEAN       g_DisksAttached = FALSE;

KIRQL SpooferProfileLock(VOID)
{
    KIRQL old;

    if (KeGetCurrentIrql() == DISPATCH_LEVEL) {
        KeAcquireSpinLockAtDpcLevel(&g_ProfileLock);
        return DISPATCH_LEVEL;
    }
    KeAcquireSpinLock(&g_ProfileLock, &old);
    return old;
}

VOID SpooferProfileUnlock(KIRQL Irql)
{
    if (Irql == DISPATCH_LEVEL)
        KeReleaseSpinLockFromDpcLevel(&g_ProfileLock);
    else
        KeReleaseSpinLock(&g_ProfileLock, Irql);
}

BOOLEAN SpooferProfileActive(VOID)
{
    KIRQL irql = SpooferProfileLock();
    BOOLEAN v = g_ProfileValid;
    SpooferProfileUnlock(irql);
    return v;
}

VOID SpooferProfileCopy(PSPOOF_PROFILE Out)
{
    KIRQL irql = SpooferProfileLock();
    RtlCopyMemory(Out, &g_Profile, sizeof(g_Profile));
    Out->Active = g_ProfileValid ? 1 : 0;
    SpooferProfileUnlock(irql);
}

VOID SanitizeProfile(PSPOOF_PROFILE p)
{
    ULONG i;

    for (i = 0; i < SPOOF_STR_LEN - 1; i++) {
        if (p->DiskSerial[i] == 0)
            break;
        if (p->DiskSerial[i] < 0x20 || p->DiskSerial[i] > 0x7E)
            p->DiskSerial[i] = '0';
    }
    p->DiskSerial[SPOOF_STR_LEN - 1] = 0;
    p->SmbiosSystemSerial[SPOOF_STR_LEN - 1] = 0;
    p->SmbiosBaseboardSerial[SPOOF_STR_LEN - 1] = 0;
    p->SmbiosChassisSerial[SPOOF_STR_LEN - 1] = 0;
    p->MachineGuid[39] = 0;
    p->ProductId[39] = 0;
    p->VolumeSerial[15] = 0;
}

VOID SpooferSetProfile(PSPOOF_PROFILE in)
{
    KIRQL irql;

    SanitizeProfile(in);
    irql = SpooferProfileLock();
    RtlCopyMemory(&g_Profile, in, sizeof(g_Profile));
    g_ProfileValid = TRUE;
    SpooferProfileUnlock(irql);
}

VOID SpooferClearProfile(VOID)
{
    KIRQL irql = SpooferProfileLock();
    g_ProfileValid = FALSE;
    SpooferProfileUnlock(irql);
}

NTSTATUS DispatchCreateClose(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);

    if (DeviceObject != g_ControlDevice)
        return DispatchPassThrough(DeviceObject, Irp);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = (sp->MajorFunction == IRP_MJ_CREATE) ? FILE_OPENED : 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static VOID SpooferUnload(PDRIVER_OBJECT DriverObject)
{
    UNICODE_STRING link;

    UNREFERENCED_PARAMETER(DriverObject);

    SpooferDetachAll();

    RtlInitUnicodeString(&link, SPOOFER_DOS_NAME);
    IoDeleteSymbolicLink(&link);

    if (g_ControlDevice) {
        IoDeleteDevice(g_ControlDevice);
        g_ControlDevice = NULL;
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING devName, dosName;
    NTSTATUS status;
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    g_DriverObject = DriverObject;
    KeInitializeSpinLock(&g_ProfileLock);
    RtlZeroMemory(&g_Profile, sizeof(g_Profile));

    RtlInitUnicodeString(&devName, SPOOFER_DEVICE_NAME);
    status = IoCreateDevice(DriverObject, 0, &devName, SPOOFER_DEVICE_TYPE,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &g_ControlDevice);
    if (!NT_SUCCESS(status))
        return status;

    RtlInitUnicodeString(&dosName, SPOOFER_DOS_NAME);
    status = IoCreateSymbolicLink(&dosName, &devName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(g_ControlDevice);
        g_ControlDevice = NULL;
        return status;
    }

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = DispatchPassThrough;

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchDeviceControl;
    DriverObject->DriverUnload = SpooferUnload;

    SpooferAttachDisks();
    g_DisksAttached = TRUE;

    return STATUS_SUCCESS;
}
