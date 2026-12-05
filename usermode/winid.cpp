#include "usermode.h"
#include <cstdio>
#include <cstring>
#include <string>

/* Windows identity vector.
 *
 * MachineGuid and ProductId are already written by the kernel path. This adds
 * the values that make a fresh install look coherent - SQM MachineId,
 * InstallDate, InstallTime - and keeps the originals in a journal so Restore
 * puts the machine back exactly as it was. */

namespace {

constexpr wchar_t kCrypt[]    = L"SOFTWARE\\Microsoft\\Cryptography";
constexpr wchar_t kCurrent[]  = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
constexpr wchar_t kSqm[]      = L"SOFTWARE\\Microsoft\\SQMClient";
constexpr wchar_t kJournal[]  = L"winid.dat";
constexpr uint32_t kMagic     = 0x44494E57; // 'WIND'
constexpr uint32_t kVersion   = 1;

struct WinId {
    wchar_t machineGuid[64];
    wchar_t productId[64];
    wchar_t sqmId[64];
    wchar_t installDate[32];
    wchar_t installTime[32];
};

bool ReadStr(HKEY root, const wchar_t *sub, const wchar_t *name, wchar_t *dst, DWORD chars)
{
    dst[0] = 0;
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS)
        return false;

    DWORD cb = chars * sizeof(wchar_t);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(k, name, nullptr, &type,
                                  reinterpret_cast<LPBYTE>(dst), &cb);
    RegCloseKey(k);

    if (st != ERROR_SUCCESS)
        return false;
    dst[chars - 1] = 0;
    return true;
}

bool WriteStr(HKEY root, const wchar_t *sub, const wchar_t *name, const wchar_t *value)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(root, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;

    LSTATUS st = RegSetValueExW(k, name, 0, REG_SZ,
                                reinterpret_cast<const BYTE *>(value),
                                static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return st == ERROR_SUCCESS;
}

void Capture(WinId &w)
{
    memset(&w, 0, sizeof(w));
    ReadStr(HKEY_LOCAL_MACHINE, kCrypt, L"MachineGuid", w.machineGuid, 64);
    ReadStr(HKEY_LOCAL_MACHINE, kCurrent, L"ProductId", w.productId, 64);
    ReadStr(HKEY_LOCAL_MACHINE, kSqm, L"MachineId", w.sqmId, 64);
    ReadStr(HKEY_LOCAL_MACHINE, kCurrent, L"InstallDate", w.installDate, 32);
    ReadStr(HKEY_LOCAL_MACHINE, kCurrent, L"InstallTime", w.installTime, 32);
}

bool Save(const WinId &w)
{
    struct Blob {
        uint32_t magic;
        uint32_t version;
        WinId    value;
    } blob{ kMagic, kVersion, w };
    return JournalWrite(kJournal, &blob, sizeof(blob));
}

bool Load(WinId &w)
{
    std::vector<BYTE> raw;
    if (!JournalRead(kJournal, raw) || raw.size() != sizeof(uint32_t) * 2 + sizeof(WinId))
        return false;

    struct Blob {
        uint32_t magic;
        uint32_t version;
        WinId    value;
    } blob{};
    memcpy(&blob, raw.data(), sizeof(blob));

    if (blob.magic != kMagic || blob.version != kVersion)
        return false;

    w = blob.value;
    return true;
}

std::wstring NewGuid()
{
    GUID g{};
    if (CoCreateGuid(&g) != S_OK)
        return L"";
    return GuidToString(g);
}

// InstallDate is seconds since the Unix epoch, InstallTime is a FILETIME in
// 100 ns ticks. Both are chosen inside the last year so a host whose Windows
// was installed two years ago does not advertise a fresh install date.
void MakeInstallStamps(std::wstring &date, std::wstring &time)
{
    LARGE_INTEGER now{};
    GetSystemTimeAsFileTime(reinterpret_cast<FILETIME *>(&now));

    const uint64_t day = 864000000000ULL; // 100 ns ticks in a day
    const uint64_t back = day * (30 + (GetTickCount64() % 300));
    uint64_t ft = now.QuadPart - back;

    uint64_t secs = ft / 10000000ULL;
    secs -= 11644473600ULL;

    wchar_t buf[32];
    swprintf_s(buf, L"%llu", static_cast<unsigned long long>(secs));
    date = buf;

    swprintf_s(buf, L"%llu", static_cast<unsigned long long>(ft));
    time = buf;
}

} // namespace

bool WinIdJournalExists(void)
{
    return JournalExists(kJournal);
}

bool WinIdApply(const SPOOF_PROFILE &p, std::wstring &err)
{
    WinId original{};
    Capture(original);

    // Overwrite the journal only when there is none: a second apply must not
    // replace the true originals with an already-spoofed set.
    if (!JournalExists(kJournal) && !Save(original)) {
        // A missing journal is not fatal for the forward path, but the restore
        // will not be exact. Report it instead of pretending.
        err = L"original identity could not be journaled";
    }

    bool ok = true;

    if (p.MachineGuid[0])
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kCrypt, L"MachineGuid", p.MachineGuid);

    if (p.ProductId[0])
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kCurrent, L"ProductId", p.ProductId);

    std::wstring sqm = NewGuid();
    if (!sqm.empty())
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kSqm, L"MachineId", sqm.c_str());

    std::wstring date, time;
    MakeInstallStamps(date, time);
    ok &= WriteStr(HKEY_LOCAL_MACHINE, kCurrent, L"InstallDate", date.c_str());
    ok &= WriteStr(HKEY_LOCAL_MACHINE, kCurrent, L"InstallTime", time.c_str());

    // WMI caches these strings per service lifetime. Touching the class pulls
    // a fresh read without restarting Winmgmt.
    std::wstring out;
    RunCommandCapture(L"powershell.exe",
                      L"-NoProfile -Command \"Get-CimInstance Win32_OperatingSystem | Out-Null\"",
                      out);

    if (!ok)
        err = L"one or more identity values were rejected";
    return ok;
}

bool WinIdRestore(std::wstring &err)
{
    WinId w{};
    if (!Load(w)) {
        err = L"no Windows identity journal";
        return false;
    }

    bool ok = true;
    if (w.machineGuid[0])
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kCrypt, L"MachineGuid", w.machineGuid);
    if (w.productId[0])
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kCurrent, L"ProductId", w.productId);
    if (w.sqmId[0])
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kSqm, L"MachineId", w.sqmId);
    if (w.installDate[0])
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kCurrent, L"InstallDate", w.installDate);
    if (w.installTime[0])
        ok &= WriteStr(HKEY_LOCAL_MACHINE, kCurrent, L"InstallTime", w.installTime);

    if (!ok) {
        err = L"restore partially failed - run as administrator";
        return false;
    }

    JournalRemove(kJournal);
    return true;
}
