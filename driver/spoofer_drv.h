#pragma once
#include "spoofer.h"

#define FILTER_DISK 1

typedef struct _SPOOF_FILTER {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Target;
    PDEVICE_OBJECT Lower;
    ULONG          Kind;
} SPOOF_FILTER, *PSPOOF_FILTER;

extern PDRIVER_OBJECT g_DriverObject;
extern PDEVICE_OBJECT g_ControlDevice;

KIRQL   SpooferProfileLock(VOID);
VOID    SpooferProfileUnlock(KIRQL Irql);
BOOLEAN SpooferProfileActive(VOID);
VOID    SpooferProfileCopy(PSPOOF_PROFILE Out);
VOID    SpooferSetProfile(PSPOOF_PROFILE Profile);
VOID    SpooferClearProfile(VOID);
VOID    SanitizeProfile(PSPOOF_PROFILE Profile);

NTSTATUS SpooferWriteRegistry(PSPOOF_PROFILE Profile);NTSTATUS SpooferAttachDisks(VOID);
VOID     SpooferDetachAll(VOID);

NTSTATUS DispatchPassThrough(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTSTATUS DispatchDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTSTATUS DispatchCreateClose(PDEVICE_OBJECT DeviceObject, PIRP Irp);
