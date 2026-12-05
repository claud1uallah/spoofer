#include "usermode.h"
#include <devguid.h>
#include <setupapi.h>
#include <cstdio>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

constexpr wchar_t kNetClass[] =
    L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e972-e325-11ce-bfc1-08002be10318}";

std::wstring MacToText(const std::vector<BYTE> &mac)
{
    wchar_t buf[16];
    swprintf_s(buf, L"%02X%02X%02X%02X%02X%02X",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return std::wstring(buf);
}

bool IsPhysicalAdapter(HKEY root, const std::wstring &sub)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS)
        return false;

    wchar_t componentId[256]{};
    DWORD cb = sizeof(componentId);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(k, L"ComponentId", nullptr, &type,
                                  reinterpret_cast<LPBYTE>(componentId), &cb);
    RegCloseKey(k);

    if (st != ERROR_SUCCESS || type != REG_SZ)
        return false;

    return wcsstr(componentId, L"pci\\") != nullptr ||
           wcsstr(componentId, L"PCI\\") != nullptr;
}

} // namespace

bool ApplyMacOverride(const std::vector<BYTE> &mac, std::wstring &err)
{
    if (mac.size() != 6) {
        err = L"mac must be 6 bytes";
        return false;
    }

    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kNetClass, 0, KEY_READ, &root) != ERROR_SUCCESS) {
        err = L"network class key not readable";
        return false;
    }

    std::wstring value = MacToText(mac);
    int written = 0;

    for (DWORD i = 0; i < 256; i++) {
        wchar_t sub[8];
        swprintf_s(sub, L"%04u", i);

        HKEY k = nullptr;
        if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_WRITE, &k) != ERROR_SUCCESS)
            continue;

        if (IsPhysicalAdapter(root, sub)) {
            LSTATUS st = RegSetValueExW(k, L"NetworkAddress", 0, REG_SZ,
                                        reinterpret_cast<const BYTE *>(value.c_str()),
                                        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
            if (st == ERROR_SUCCESS)
                written++;
        }
        RegCloseKey(k);
    }

    RegCloseKey(root);

    if (written == 0) {
        err = L"no physical adapters found under the network class key";
        return false;
    }
    return true;
}

bool ClearMacOverride(std::wstring &err)
{
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kNetClass, 0, KEY_READ, &root) != ERROR_SUCCESS) {
        err = L"network class key not readable";
        return false;
    }

    int removed = 0;
    for (DWORD i = 0; i < 256; i++) {
        wchar_t sub[8];
        swprintf_s(sub, L"%04u", i);

        HKEY k = nullptr;
        if (RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS)
            continue;

        if (RegDeleteValueW(k, L"NetworkAddress") == ERROR_SUCCESS)
            removed++;
        RegCloseKey(k);
    }

    RegCloseKey(root);

    if (removed == 0)
        err = L"no NetworkAddress overrides present";
    return removed > 0;
}

bool RestartNetworkAdapters(void)
{
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_NET, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE)
        return false;

    bool any = false;
    SP_DEVINFO_DATA dd{};
    dd.cbSize = sizeof(dd);

    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dd); i++) {
        SP_PROPCHANGE_PARAMS pc{};
        pc.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
        pc.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        pc.StateChange = DICS_PROPCHANGE;
        pc.Scope = DICS_FLAG_GLOBAL;
        pc.HwProfile = 0;

        if (SetupDiSetClassInstallParamsW(set, &dd,
                                          &pc.ClassInstallHeader, sizeof(pc))) {
            if (SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &dd))
                any = true;
        }
    }

    SetupDiDestroyDeviceInfoList(set);
    return any;
}
