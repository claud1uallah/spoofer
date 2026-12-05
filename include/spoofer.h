#pragma once

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif

#define SPOOFER_DEVICE_NAME  L"\\Device\\HwidSpoofer"
#define SPOOFER_DOS_NAME     L"\\DosDevices\\HwidSpoofer"
#define SPOOFER_WIN32_NAME   L"\\\\.\\HwidSpoofer"
#define SPOOFER_SERVICE_NAME L"HwidSpoofer"
#define SPOOFER_DEVICE_TYPE  0x8A21

#define IOCTL_SPOOF_APPLY  ((DWORD)CTL_CODE(SPOOFER_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS))
#define IOCTL_SPOOF_CLEAR  ((DWORD)CTL_CODE(SPOOFER_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS))
#define IOCTL_SPOOF_STATE  ((DWORD)CTL_CODE(SPOOFER_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS))

#define SPOOF_TAG     'fxoS'
#define SPOOF_STR_LEN 64

typedef struct _SPOOF_PROFILE {
    CHAR  DiskSerial[SPOOF_STR_LEN];
    CHAR  SmbiosSystemSerial[SPOOF_STR_LEN];
    CHAR  SmbiosBaseboardSerial[SPOOF_STR_LEN];
    CHAR  SmbiosChassisSerial[SPOOF_STR_LEN];
    WCHAR MachineGuid[40];
    WCHAR ProductId[40];
    WCHAR VolumeSerial[16];
    UCHAR Mac[6];
    UCHAR MacValid;
    UCHAR Active;
    UCHAR Reserved[3];
} SPOOF_PROFILE, *PSPOOF_PROFILE;
