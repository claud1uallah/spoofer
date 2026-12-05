#include "usermode.h"
#include <cstdio>
#include <cstring>

namespace {

constexpr DWORD kSectorSize = 512;

bool LockVolume(HANDLE h, DWORD &err)
{
    DWORD bytes = 0;
    bool dismounted = false;
    DWORD lockErr = ERROR_SUCCESS;

    if (DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &bytes, nullptr))
        return true;
    lockErr = GetLastError();

    // Dismount drops the filesystem and lets the raw handle through even when
    // other processes hold files open. Some volumes only accept this order.
    if (DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &bytes, nullptr)) {
        dismounted = true;
    } else {
        err = GetLastError();
    }

    if (DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &bytes, nullptr))
        return true;

    if (dismounted)
        return true;

    err = (err == ERROR_SUCCESS) ? lockErr : err;
    return false;
}

void WriteLe32(BYTE *p, uint32_t v)
{
    p[0] = static_cast<BYTE>(v);
    p[1] = static_cast<BYTE>(v >> 8);
    p[2] = static_cast<BYTE>(v >> 16);
    p[3] = static_cast<BYTE>(v >> 24);
}

struct Layout {
    const char *name;
    DWORD       offset;
    DWORD       width;
    DWORD       probeOffset;
    const char *probe;
};

// Boot sector serial offsets, per filesystem. NTFS keeps a 64-bit serial at 0x48,
// GetVolumeInformation reports its low dword.
const Layout kLayouts[] = {
    { "NTFS",  0x48, 8, 0x03, "NTFS    " },
    { "exFAT", 0x64, 4, 0x03, "EXFAT   " },
    { "FAT32", 0x43, 4, 0x52, "FAT32   " },
    { "FAT16", 0x27, 4, 0x36, "FAT"     },
};

const Layout *Detect(const BYTE *sector)
{
    for (const Layout &l : kLayouts) {
        if (memcmp(sector + l.probeOffset, l.probe, strlen(l.probe)) == 0)
            return &l;
    }
    return nullptr;
}

} // namespace

bool WriteVolumeSerial(wchar_t drive, uint32_t serial, bool dryRun, std::wstring &err)
{
    wchar_t path[16];
    swprintf_s(path, L"\\\\.\\%c:", drive);

    // Exclusive open works on data volumes; the system volume usually needs
    // the shared fallback because something always holds a handle to it.
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE) {
        err = L"volume in use - could not open for raw write";
        return false;
    }

    BYTE sector[kSectorSize]{};
    DWORD bytes = 0;

    SetFilePointer(h, 0, nullptr, FILE_BEGIN);
    if (!ReadFile(h, sector, kSectorSize, &bytes, nullptr) || bytes != kSectorSize) {
        err = L"read boot sector failed: " + std::to_wstring(GetLastError());
        CloseHandle(h);
        return false;
    }

    const Layout *layout = Detect(sector);
    if (!layout) {
        err = L"unrecognised filesystem on that volume";
        CloseHandle(h);
        return false;
    }

    if (dryRun) {
        wchar_t off[16];
        wchar_t name[16];
        swprintf_s(off, L"%X", layout->offset);
        swprintf_s(name, L"%hs", layout->name);
        err = L"dry run: would write ";
        err += std::to_wstring(serial);
        err += L" at 0x";
        err += off;
        err += L" (";
        err += name;
        err += L")";
        CloseHandle(h);
        return true;
    }

    DWORD lockErr = 0;
    if (!LockVolume(h, lockErr)) {
        CloseHandle(h);
        err = (lockErr == ERROR_ACCESS_DENIED)
                  ? L"the running system disk cannot be re-serialised - Windows write-protects its boot sector; a data volume writes fine"
                  : L"lock volume failed: " + std::to_wstring(lockErr);
        return false;
    }

    WriteLe32(sector + layout->offset, serial);
    if (layout->width == 8)
        WriteLe32(sector + layout->offset + 4, 0);

    SetFilePointer(h, 0, nullptr, FILE_BEGIN);
    BOOL wrote = WriteFile(h, sector, kSectorSize, &bytes, nullptr);
    DWORD writeErr = GetLastError();

    DeviceIoControl(h, FSCTL_UNLOCK_VOLUME, nullptr, 0, nullptr, 0, &bytes, nullptr);
    CloseHandle(h);

    if (!wrote || bytes != kSectorSize) {
        err = (writeErr == ERROR_ACCESS_DENIED)
                  ? L"volume is busy - boot sector write denied; serial unchanged"
                  : L"write boot sector failed: " + std::to_wstring(writeErr);
        return false;
    }
    return true;
}

bool RestoreVolumeSerialFromDisk(wchar_t drive, std::wstring &err)
{
    UNREFERENCED_PARAMETER(drive);
    err = L"volume serial is stored in the boot sector; restore it by writing the original value";
    return false;
}
