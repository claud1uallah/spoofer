#include <ntddk.h>
#include <ntstrsafe.h>
#include <ntddstor.h>
#include "spoofer.h"
#include "spoofer_drv.h"

#define MAX_DISKS 16

static PDEVICE_OBJECT g_Filters[MAX_DISKS];
static ULONG          g_FilterCount = 0;

typedef struct _DISK_CTX {
    PVOID Buffer;
    ULONG Length;
} DISK_CTX, *PDISK_CTX;

NTSTATUS DispatchPassThrough(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PSPOOF_FILTER f = (PSPOOF_FILTER)DeviceObject->DeviceExtension;

    if (!f || !f->Lower) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(f->Lower, Irp);
}

static NTSTATUS DiskControlComplete(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    PDISK_CTX ctx = (PDISK_CTX)Context;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Irp->PendingReturned)
        IoMarkIrpPending(Irp);

    if (ctx && ctx->Buffer &&
        NT_SUCCESS(Irp->IoStatus.Status) &&
        Irp->IoStatus.Information >= sizeof(STORAGE_DEVICE_DESCRIPTOR))
    {
        PSTORAGE_DEVICE_DESCRIPTOR desc = (PSTORAGE_DEVICE_DESCRIPTOR)ctx->Buffer;
        ULONG limit = ctx->Length;

        if ((ULONG_PTR)Irp->IoStatus.Information < limit)
            limit = (ULONG)Irp->IoStatus.Information;

        if (desc->SerialNumberOffset != 0 && desc->SerialNumberOffset < limit) {
            PCHAR dst = (PCHAR)ctx->Buffer + desc->SerialNumberOffset;
            ULONG avail = limit - desc->SerialNumberOffset;
            ULONG orig = 0;
            size_t len = 0;
            SPOOF_PROFILE profile;

            while (orig < avail && dst[orig] != 0)
                orig++;

            SpooferProfileCopy(&profile);

            if (profile.Active && orig > 0 &&
                NT_SUCCESS(RtlStringCchLengthA(profile.DiskSerial, SPOOF_STR_LEN, &len)) &&
                len > 0)
            {
                ULONG n = ((ULONG)len < orig) ? (ULONG)len : orig;

                RtlCopyMemory(dst, profile.DiskSerial, n);
                if (n < orig)
                    RtlFillMemory(dst + n, orig - n, ' ');
            }
        }
    }

    if (ctx)
        ExFreePoolWithTag(ctx, SPOOF_TAG);

    return STATUS_SUCCESS;
}

NTSTATUS DispatchDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PSPOOF_FILTER f = (PSPOOF_FILTER)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION sp;

    if (DeviceObject == g_ControlDevice) {
        PIO_STACK_LOCATION cs = IoGetCurrentIrpStackLocation(Irp);
        NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
        ULONG_PTR info = 0;

        switch (cs->Parameters.DeviceIoControl.IoControlCode) {

        case IOCTL_SPOOF_APPLY:
            if (cs->Parameters.DeviceIoControl.InputBufferLength < sizeof(SPOOF_PROFILE)) {
                st = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            SpooferSetProfile((PSPOOF_PROFILE)Irp->AssociatedIrp.SystemBuffer);
            st = SpooferWriteRegistry((PSPOOF_PROFILE)Irp->AssociatedIrp.SystemBuffer);
            break;

        case IOCTL_SPOOF_CLEAR:
            SpooferClearProfile();
            st = STATUS_SUCCESS;
            break;

        case IOCTL_SPOOF_STATE:
            if (cs->Parameters.DeviceIoControl.OutputBufferLength < sizeof(SPOOF_PROFILE)) {
                st = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            SpooferProfileCopy((PSPOOF_PROFILE)Irp->AssociatedIrp.SystemBuffer);
            info = sizeof(SPOOF_PROFILE);
            st = STATUS_SUCCESS;
            break;

        default:
            break;
        }

        Irp->IoStatus.Status = st;
        Irp->IoStatus.Information = info;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;
    }

    if (!f || !f->Lower)
        return DispatchPassThrough(DeviceObject, Irp);

    sp = IoGetCurrentIrpStackLocation(Irp);

    if (f->Kind == FILTER_DISK &&
        sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_STORAGE_QUERY_PROPERTY &&
        sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(STORAGE_DEVICE_DESCRIPTOR) &&
        Irp->AssociatedIrp.SystemBuffer != NULL &&
        ((PSTORAGE_PROPERTY_QUERY)Irp->AssociatedIrp.SystemBuffer)->PropertyId == StorageDeviceProperty &&
        SpooferProfileActive())
    {
        PDISK_CTX ctx = (PDISK_CTX)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(DISK_CTX), SPOOF_TAG);

        if (ctx) {
            ctx->Buffer = Irp->AssociatedIrp.SystemBuffer;
            ctx->Length = sp->Parameters.DeviceIoControl.OutputBufferLength;
            IoCopyCurrentIrpStackLocationToNext(Irp);
            IoSetCompletionRoutine(Irp, DiskControlComplete, ctx, TRUE, TRUE, TRUE);
            return IoCallDriver(f->Lower, Irp);
        }
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(f->Lower, Irp);
}

static NTSTATUS AttachDiskFilter(PDEVICE_OBJECT Target)
{
    PDEVICE_OBJECT dev = NULL;
    PSPOOF_FILTER f;
    NTSTATUS status;

    status = IoCreateDevice(g_DriverObject, sizeof(SPOOF_FILTER), NULL,
                            FILE_DEVICE_DISK, FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (!NT_SUCCESS(status))
        return status;

    f = (PSPOOF_FILTER)dev->DeviceExtension;
    f->Self = dev;
    f->Target = Target;
    f->Kind = FILTER_DISK;

    dev->Flags |= (Target->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO));
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    dev->AlignmentRequirement = Target->AlignmentRequirement;

    f->Lower = IoAttachDeviceToDeviceStack(dev, Target);
    if (!f->Lower) {
        IoDeleteDevice(dev);
        return STATUS_NO_SUCH_DEVICE;
    }

    if (g_FilterCount < MAX_DISKS)
        g_Filters[g_FilterCount++] = dev;
    return STATUS_SUCCESS;
}

static VOID MakeDiskName(PWSTR buf, ULONG index)
{
    static const WCHAR prefix[] = L"\\Device\\Harddisk";
    WCHAR digits[8];
    ULONG n = 0, d = 0;

    for (; prefix[n]; n++)
        buf[n] = prefix[n];

    if (index == 0) {
        digits[d++] = L'0';
    } else {
        while (index) {
            digits[d++] = (WCHAR)(L'0' + (index % 10));
            index /= 10;
        }
    }
    while (d)
        buf[n++] = digits[--d];

    buf[n++] = L'\\';
    buf[n++] = L'D';
    buf[n++] = L'R';
    buf[n++] = L'0';
    buf[n] = 0;
}

NTSTATUS SpooferAttachDisks(VOID)
{
    ULONG i;
    ULONG attached = 0;

    // \Device\HarddiskN\DR0 is the disk class device that PhysicalDriveN
    // opens. No private object-manager APIs are needed.
    for (i = 0; i < MAX_DISKS; i++) {
        WCHAR buf[64];
        UNICODE_STRING name;
        PFILE_OBJECT fileObj = NULL;
        PDEVICE_OBJECT target = NULL;
        NTSTATUS st;

        MakeDiskName(buf, i);
        RtlInitUnicodeString(&name, buf);

        st = IoGetDeviceObjectPointer(&name, FILE_READ_ATTRIBUTES, &fileObj, &target);
        if (!NT_SUCCESS(st))
            continue;

        if (NT_SUCCESS(AttachDiskFilter(target)))
            attached++;
        ObDereferenceObject(fileObj);
    }
    return attached ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

VOID SpooferDetachAll(VOID)
{
    ULONG i;

    for (i = 0; i < g_FilterCount; i++) {
        PSPOOF_FILTER f = (PSPOOF_FILTER)g_Filters[i]->DeviceExtension;
        if (f && f->Lower) {
            IoDetachDevice(f->Lower);
            f->Lower = NULL;
        }
        IoDeleteDevice(g_Filters[i]);
        g_Filters[i] = NULL;
    }
    g_FilterCount = 0;
}
