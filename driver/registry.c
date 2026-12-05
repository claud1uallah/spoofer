#include <ntddk.h>
#include <ntstrsafe.h>
#include "spoofer.h"
#include "spoofer_drv.h"

static PCWSTR Widen(PCSTR Ascii, PWSTR Out, ULONG Cch)
{
    ULONG i = 0;

    if (Cch == 0)
        return Out;

    while (Ascii[i] && (i + 1) < Cch) {
        Out[i] = (WCHAR)(UCHAR)Ascii[i];
        i++;
    }
    Out[i] = 0;
    return Out;
}

static NTSTATUS SetRegSz(PCWSTR Path, PCWSTR Name, PCWSTR Value)
{
    UNICODE_STRING keyName, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    NTSTATUS status;
    size_t cb = 0;

    RtlInitUnicodeString(&keyName, Path);
    InitializeObjectAttributes(&oa, &keyName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    status = ZwOpenKey(&hKey, KEY_SET_VALUE, &oa);
    if (!NT_SUCCESS(status))
        return status;

    status = RtlStringCbLengthW(Value, 1024, &cb);
    if (NT_SUCCESS(status)) {
        RtlInitUnicodeString(&valName, Name);
        status = ZwSetValueKey(hKey, &valName, 0, REG_SZ,
                               (PVOID)Value, (ULONG)(cb + sizeof(WCHAR)));
    }

    ZwClose(hKey);
    return status;
}

NTSTATUS SpooferWriteRegistry(PSPOOF_PROFILE p)
{
    WCHAR buf[128];
    NTSTATUS status = STATUS_SUCCESS;
    NTSTATUS s;

#define TRY(call) do { s = (call); if (!NT_SUCCESS(s) && NT_SUCCESS(status)) status = s; } while (0)

    // An empty field means the operator switched that vector off; leave the live value alone.
    if (p->SmbiosSystemSerial[0]) {
        TRY(SetRegSz(L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS",
                     L"SystemSerialNumber",
                     Widen(p->SmbiosSystemSerial, buf, 128)));
    }

    if (p->SmbiosBaseboardSerial[0]) {
        TRY(SetRegSz(L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS",
                     L"BaseBoardSerialNumber",
                     Widen(p->SmbiosBaseboardSerial, buf, 128)));
    }

    if (p->SmbiosChassisSerial[0]) {
        TRY(SetRegSz(L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS",
                     L"ChassisSerialNumber",
                     Widen(p->SmbiosChassisSerial, buf, 128)));
    }

    if (p->MachineGuid[0]) {
        TRY(SetRegSz(L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Cryptography",
                     L"MachineGuid", p->MachineGuid));
    }

    if (p->ProductId[0]) {
        TRY(SetRegSz(L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                     L"ProductId", p->ProductId));
    }

#undef TRY

    return status;
}
