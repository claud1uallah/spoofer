#include "usermode.h"
#include <cstdio>
#include <string>
#include <vector>

/* WMI hardware identity.
 *
 * Win32_BIOS, Win32_BaseBoard and Win32_ComputerSystemProduct are served from
 * the firmware table by mssmbios, so user mode cannot rewrite the class values
 * themselves. What it can rewrite is the two registry surfaces those classes
 * are mirrored into and that game probes read directly:
 *
 *   HKLM\HARDWARE\DESCRIPTION\System\BIOS
 *   HKLM\SYSTEM\CurrentControlSet\Control\SystemInformation
 *
 * SystemInformation also carries ComputerHardwareId(s) - the GUIDs Windows
 * derives from the SMBIOS fields and several titles hash as a machine id. They
 * are regenerated from the same seed as everything else, so the machine keeps
 * one coherent story instead of a fresh set every launch.
 *
 * Both keys are journaled before the first write, so Restore puts the real
 * strings back rather than guessing them. */

namespace {

constexpr wchar_t kBIOS[]    = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
constexpr wchar_t kSysInfo[] = L"SYSTEM\\CurrentControlSet\\Control\\SystemInformation";

constexpr wchar_t kJournalBios[] = L"wmi_bios.dat";
constexpr wchar_t kJournalInfo[] = L"wmi_info.dat";

bool SetStr(const wchar_t *sub, const wchar_t *name, const std::wstring &value)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;

    LSTATUS st = RegSetValueExW(k, name, 0, REG_SZ,
                                reinterpret_cast<const BYTE *>(value.c_str()),
                                static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return st == ERROR_SUCCESS;
}

bool SetMulti(const wchar_t *sub, const wchar_t *name,
              const std::vector<std::wstring> &values)
{
    std::wstring blob;
    for (const std::wstring &v : values) {
        blob += v;
        blob.push_back(L'\0');
    }
    blob.push_back(L'\0');

    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;

    LSTATUS st = RegSetValueExW(k, name, 0, REG_MULTI_SZ,
                                reinterpret_cast<const BYTE *>(blob.data()),
                                static_cast<DWORD>(blob.size() * sizeof(wchar_t)));
    RegCloseKey(k);
    return st == ERROR_SUCCESS;
}

bool JournalOnce(const wchar_t *sub, const wchar_t *name)
{
    if (JournalExists(name))
        return true;

    std::wstring err;
    // A missing journal is not fatal forward - the write still applies - but
    // Restore will not be exact, so the caller reports it.
    return JournalSaveRegistry(HKEY_LOCAL_MACHINE, sub, name, err);
}

/* Board identities that exist in the world. A spoofed machine that reports a
 * serial with no vendor behind it is the anomaly the real values avoid, so the
 * vendor, board and BIOS strings are moved as one block. */
struct Board {
    const wchar_t *vendor;
    const wchar_t *board;
    const wchar_t *biosVendor;
    const wchar_t *family;
    const wchar_t *version;
};

const Board kBoards[] = {
    { L"Micro-Star International Co., Ltd.",
      L"MAG B660M MORTAR WIFI DDR4 (MS-7D42)",
      L"American Megatrends International, LLC.", L"B660", L"1.40" },
    { L"Gigabyte Technology Co., Ltd.",
      L"B550M DS3H",
      L"American Megatrends International, LLC.", L"B550", L"F16" },
    { L"ASRock",
      L"B450M Steel Legend",
      L"American Megatrends Inc.", L"B450", L"P4.30" },
    { L"ASUSTeK COMPUTER INC.",
      L"TUF GAMING B560M-PLUS",
      L"American Megatrends Inc.", L"B560", L"1203" },
    { L"Gigabyte Technology Co., Ltd.",
      L"Z690 UD AX DDR4",
      L"American Megatrends International, LLC.", L"Z690", L"F6" },
};

std::wstring BiosDate(uint64_t pick)
{
    // Dates the board could plausibly ship with: 2019 through 2024.
    static const wchar_t *months[] = { L"01", L"02", L"03", L"04", L"05", L"06",
                                       L"07", L"08", L"09", L"10", L"11", L"12" };
    const unsigned year  = 2019u + static_cast<unsigned>((pick >> 8) % 6u);
    const unsigned month = static_cast<unsigned>((pick >> 16) % 12u);
    const unsigned day   = 1u + static_cast<unsigned>((pick >> 24) % 28u);

    wchar_t buf[16];
    swprintf_s(buf, L"%s/%02u/%u", months[month], day, year);
    return buf;
}

} // namespace

bool WmiIdentityApply(const SPOOF_PROFILE &p, std::wstring &detail)
{
    const std::wstring seed = p.MachineGuid[0] ? p.MachineGuid : L"unseeded";
    const uint64_t pick = IdentityMix(seed, 0x4D494457ULL); // 'WDIM'

    const Board &board = kBoards[(pick >> 5) % (sizeof(kBoards) / sizeof(kBoards[0]))];

    const std::wstring product  = board.board;
    const std::wstring family   = board.family;
    const std::wstring version  = board.version;
    const std::wstring biosDate = BiosDate(pick);

    bool ok = true;
    int  written = 0;

    if (!JournalOnce(kBIOS, kJournalBios))
        detail = L"BIOS key could not be journaled; ";

    ok &= SetStr(kBIOS, L"SystemManufacturer", board.vendor);
    ok &= SetStr(kBIOS, L"SystemProductName", product);
    ok &= SetStr(kBIOS, L"SystemVersion", version);
    ok &= SetStr(kBIOS, L"SystemFamily", family);
    ok &= SetStr(kBIOS, L"SystemSKU", L"SKU");
    ok &= SetStr(kBIOS, L"BaseBoardManufacturer", board.vendor);
    ok &= SetStr(kBIOS, L"BaseBoardProduct", product);
    ok &= SetStr(kBIOS, L"BIOSVendor", board.biosVendor);
    ok &= SetStr(kBIOS, L"BIOSVersion", version);
    ok &= SetStr(kBIOS, L"BIOSReleaseDate", biosDate);
    ok &= SetStr(kBIOS, L"ChassisAssetTag", L"Default string");
    written += 11;

    if (!JournalOnce(kSysInfo, kJournalInfo))
        detail += L"SystemInformation could not be journaled; ";

    ok &= SetStr(kSysInfo, L"SystemManufacturer", board.vendor);
    ok &= SetStr(kSysInfo, L"SystemProductName", product);
    ok &= SetStr(kSysInfo, L"BIOSVersion", version);
    ok &= SetStr(kSysInfo, L"BIOSReleaseDate", biosDate);
    written += 4;

    // ComputerHardwareId is the single value Windows picks as "the" hardware
    // id; ComputerHardwareIds is the full derived set. Both are rebuilt from
    // the machine seed so they stay put between launches.
    std::vector<std::wstring> ids;
    ids.push_back(IdentityGuid(L"hwid-main", seed));
    for (int i = 0; i < 5; i++) {
        wchar_t tag[32];
        swprintf_s(tag, L"hwid-set-%d", i);
        ids.push_back(IdentityGuid(tag, seed));
    }

    ok &= SetStr(kSysInfo, L"ComputerHardwareId", ids[0]);
    std::vector<std::wstring> rest(ids.begin() + 1, ids.end());
    ok &= SetMulti(kSysInfo, L"ComputerHardwareIds", rest);
    written += 2;

    if (detail.empty())
        detail = L"BIOS strings + SystemInformation + " +
                 std::to_wstring(ids.size()) + L" hardware GUIDs";
    else
        detail += std::to_wstring(written) + L" values written";

    return ok && written > 0;
}

bool WmiIdentityRestore(std::wstring &err)
{
    bool any = false;
    bool ok = true;

    if (JournalExists(kJournalBios)) {
        std::wstring e;
        ok &= JournalRestoreRegistry(HKEY_LOCAL_MACHINE, kJournalBios, e);
        if (!ok)
            err = e;
        any = true;
    }
    if (JournalExists(kJournalInfo)) {
        std::wstring e;
        ok &= JournalRestoreRegistry(HKEY_LOCAL_MACHINE, kJournalInfo, e);
        if (!ok)
            err = e;
        any = true;
    }

    if (!any) {
        err = L"no WMI identity journal";
        return false;
    }
    if (!ok) {
        err = L"WMI identity restored partially - run as administrator";
        return false;
    }
    return true;
}
