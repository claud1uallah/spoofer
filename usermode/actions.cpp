#include "actions.h"
#include "usermode.h"
#include <shellapi.h>
#include <cstring>
#include <cstdio>

EngineState g_engine;

namespace {

void (*g_logSink)(const std::wstring &) = nullptr;
void (*g_statusSink)(const std::wstring &) = nullptr;

// Relaunch elevated. Returns true when a second process was started, in which
// case this one is expected to step aside.
bool RelaunchElevated(const wchar_t *params)
{
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = params;
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

} // namespace

void SetEngineSinks(void (*log)(const std::wstring &), void (*status)(const std::wstring &))
{
    g_logSink = log;
    g_statusSink = status;
}

void EngLog(const std::wstring &line)
{
    if (g_logSink)
        g_logSink(line);
}

void EngStatus(const std::wstring &s)
{
    if (g_statusSink)
        g_statusSink(s);
}

std::wstring ActAsciiToWide(const char *s)
{
    std::wstring out;
    for (; s && *s; s++)
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return out;
}

std::wstring ActMacText(const SPOOF_PROFILE &p)
{
    wchar_t buf[32];
    swprintf_s(buf, L"%02X:%02X:%02X:%02X:%02X:%02X",
               p.Mac[0], p.Mac[1], p.Mac[2], p.Mac[3], p.Mac[4], p.Mac[5]);
    return buf;
}

const wchar_t *ActVectorLabel(int v)
{
    static const wchar_t *labels[V_COUNT] = {
        L"Spoof Disk Serial", L"Unlink Rob Run", L"Gen MachineGuid",
        L"Gen SMBIOS + WMI IDs", L"Gen MAC Address", L"Spoof Volume Serial",
        L"Spoof TPM Identity"
    };
    return labels[v];
}

std::wstring ActVectorValue(int v)
{
    switch (v) {
    case V_DISK:    return ActAsciiToWide(g_engine.profile.DiskSerial);
    case V_UNLINK:  return L"disk traces + cloud cache";
    case V_GUID:    return g_engine.profile.MachineGuid;
    case V_SMBIOS:  return ActAsciiToWide(g_engine.profile.SmbiosBaseboardSerial);
    case V_MAC:     return ActMacText(g_engine.profile);
    case V_VOLUME:  return g_engine.profile.VolumeSerial;
    case V_TPM: {
        HKEY k = nullptr;
        bool quote = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                                   L"SYSTEM\\CurrentControlSet\\Services\\TPM\\PlatformQuoteKeys",
                                   0, KEY_READ, &k) == ERROR_SUCCESS;
        if (k)
            RegCloseKey(k);
        return quote ? L"quote key present - will be cleared" : L"identity cleared - re-provisions";
    }
    default:        return L"";
    }
}

std::vector<uint32_t> ActSelectedTraces()
{
    const std::vector<TraceTarget> &targets = TraceTargets();
    if (g_engine.traceOn.size() != targets.size())
        g_engine.traceOn.assign(targets.size(), true);

    std::vector<uint32_t> out;
    for (uint32_t i = 0; i < targets.size(); i++) {
        if (g_engine.traceOn[i])
            out.push_back(i);
    }
    return out;
}

void ActDefaults()
{
    for (int i = 0; i < V_COUNT; i++) g_engine.toggles[i] = true;
    for (int i = 0; i < X_COUNT; i++) g_engine.extra[i] = true;
    g_engine.traceOn.assign(TraceTargets().size(), true);
    ActRegenerate();
}

void ActRegenerate()
{
    MakeProfile(g_engine.profile);
    EngStatus(L"fresh identity set generated");
}

void ActRegenerateFirmware()
{
    MakeFirmwareIds(g_engine.fwUuid, g_engine.fwCpu);
}

namespace {

void ReportTraces(const TraceReport &r, bool dryRun)
{
    // Failures are the only lines worth surfacing one by one; the rest is a
    // count, or the console turns into a wall of [OK] temp paths.
    for (const std::wstring &line : r.lines) {
        if (line.rfind(L"[ERR]", 0) == 0)
            EngLog(line);
    }
    if (dryRun) {
        EngLog(L"preview - " + std::to_wstring(r.removed) + L" present, " +
               std::to_wstring(r.missing) + L" not found");
    } else {
        EngLog(L"[OK] traces cleaned - " + std::to_wstring(r.removed) +
               L" removed, " + std::to_wstring(r.failed) + L" locked, " +
               std::to_wstring(r.missing) + L" absent");
    }
}

} // namespace

void ActClean(bool dryRun)
{
    TraceReport r = CleanSelectedTraces(ActSelectedTraces(), dryRun);
    ReportTraces(r, dryRun);
    EngStatus(dryRun ? L"preview complete" : L"cleaner done");
}

void ActRestoreReg()
{
    std::wstring err;
    if (RestoreTraceRegistryJournals(err)) {
        EngLog(L"[OK] registry traces restored from journal");
        EngStatus(L"registry traces restored");
    } else {
        EngLog(L"note - " + err);
        EngStatus(L"nothing to restore");
    }
}

void ActRestoreAll()
{
    HANDLE dev = INVALID_HANDLE_VALUE;
    DWORD err = 0;
    if (OpenSpoofer(dev, err)) {
        ClearProfile(dev);
        CloseHandle(dev);
        g_engine.profile.Active = 0;
    }

    std::wstring e;
    if (ClearMacOverride(e))
        RestartNetworkAdapters();

    {
        std::wstring werr;
        if (WinIdRestore(werr))
            EngLog(L"[OK] Windows identity restored from journal");
        else
            EngLog(L"note winid: " + werr);
    }

    {
        std::wstring werr;
        if (WmiIdentityRestore(werr))
            EngLog(L"[OK] WMI hardware restored from journal");
        else
            EngLog(L"note WMI: " + werr);
    }

    {
        std::wstring serr;
        if (SurfacesRestore(serr))
            EngLog(L"[OK] CPU strings, machine name and BuildGUID restored from journal");
        else
            EngLog(L"note surfaces: " + serr);
    }

    {
        std::wstring terr;
        if (TpmIdentityRestore(terr))
            EngLog(L"[OK] TPM key material restored from journal");
        else
            EngLog(L"note TPM: " + terr);
    }

    {
        std::wstring serr;
        SentryRestoreIdentity(serr);
        EngLog(L"note sentry: " + serr);
    }

    ActRestoreReg();
    EngLog(L"done - volume serial keeps the written value until you set it back");
    EngStatus(L"defaults restored");
}

void ActResetOptions()
{
    ActDefaults();
    EngLog(L"[OK] options reset - every vector on, identity regenerated");
    EngStatus(L"options reset");
}

bool ActStart()
{
    // Single entry point. Elevation, then every enabled vector, the driver
    // attempt and the trace pass - in that order, one click.
    if (!IsElevated()) {
        EngLog(L"elevation required - relaunching as administrator");
        if (RelaunchElevated(L"--auto")) {
            EngLog(L"[OK] second process started elevated - this window can close");
            EngStatus(L"elevated instance started");
            return false;
        }
        EngLog(L"error - UAC declined, right-click and Run as administrator");
        EngStatus(L"UAC declined");
        return false;
    }

    EngLog(L"=== start - whole chain ===");
    EngLog(L"[OK] elevated");

    if (AddFolderExclusion())
        EngLog(L"[OK] Defender exclusion set");
    else
        EngLog(L"note - Defender exclusion not set (not required)");

    SPOOF_PROFILE p = g_engine.profile;

    if (!g_engine.toggles[V_DISK])    memset(p.DiskSerial, 0, sizeof(p.DiskSerial));
    if (!g_engine.toggles[V_SMBIOS]) {
        memset(p.SmbiosSystemSerial, 0, sizeof(p.SmbiosSystemSerial));
        memset(p.SmbiosBaseboardSerial, 0, sizeof(p.SmbiosBaseboardSerial));
        memset(p.SmbiosChassisSerial, 0, sizeof(p.SmbiosChassisSerial));
    }
    if (!g_engine.toggles[V_GUID])    memset(p.MachineGuid, 0, sizeof(p.MachineGuid));
    if (!g_engine.toggles[V_MAC])     p.MacValid = 0;
    if (!g_engine.toggles[V_VOLUME])  memset(p.VolumeSerial, 0, sizeof(p.VolumeSerial));

    EngLog(L"applying identity - stable across sessions, seeded on this machine");

    if (WriteIdentityRegistry(p))
        EngLog(L"[OK] registry identity written - SMBIOS serials, MachineGuid, ProductId");
    else
        EngLog(L"error - registry write failed, run as administrator");

    {
        std::wstring wid;
        if (WinIdApply(p, wid))
            EngLog(L"[OK] Windows identity - MachineGuid, ProductId, SQM MachineId, install stamps");
        else
            EngLog(L"note winid: " + wid);
    }

    if (g_engine.toggles[V_SMBIOS]) {
        std::wstring wmi;
        if (WmiIdentityApply(p, wmi))
            EngLog(L"[OK] WMI hardware - " + wmi);
        else
            EngLog(L"note WMI: " + wmi);
    } else {
        EngLog(L"note - WMI identity skipped by toggle");
    }

    if (g_engine.toggles[V_TPM]) {
        std::wstring tpm;
        if (TpmIdentityApply(g_engine.profile.MachineGuid, tpm))
            EngLog(L"[OK] TPM identity - " + tpm);
        else
            EngLog(L"note TPM: " + tpm);

        std::wstring evict;
        if (TpmEvictEacKey(evict))
            EngLog(L"[OK] TPM NVRAM - " + evict);
        else
            EngLog(L"note TPM NVRAM: " + evict);
    } else {
        EngLog(L"note - TPM identity skipped by toggle");
    }

    if (g_engine.toggles[V_SMBIOS]) {
        std::wstring surf;
        if (SurfacesApply(p, surf))
            EngLog(L"[OK] read surfaces - " + surf);
        else
            EngLog(L"note surfaces: " + surf);
    } else {
        EngLog(L"note - read surfaces skipped with the SMBIOS toggle");
    }

    if (g_engine.toggles[V_VOLUME]) {
        uint32_t serial = static_cast<uint32_t>(wcstoul(p.VolumeSerial, nullptr, 16));
        std::wstring e;
        if (WriteVolumeSerial(g_engine.volumeDrive, serial, false, e))
            EngLog(L"[OK] volume serial written to " + std::wstring(1, g_engine.volumeDrive) +
                   L": - applies on remount");
        else
            EngLog(L"note volume: " + e);
    }

    if (g_engine.toggles[V_MAC] && p.MacValid) {
        std::vector<BYTE> mac(p.Mac, p.Mac + 6);
        std::wstring e;
        if (ApplyMacOverride(mac, e)) {
            RestartNetworkAdapters();
            EngLog(L"[OK] MAC override written, adapters restarted");
        } else {
            EngLog(L"error MAC: " + e);
        }
    }

    // Test signing is never touched. The driver is unsigned, so it either
    // loads on a machine that already allows it or it is skipped; every other
    // vector is user mode and does not depend on it.
    if (!g_engine.toggles[V_DISK]) {
        EngLog(L"note - disk filter disabled by toggle");
    } else {
        HANDLE dev = INVALID_HANDLE_VALUE;
        DWORD err = 0;
        if (OpenSpoofer(dev, err)) {
            if (SendProfile(dev, p)) {
                EngLog(L"[OK] kernel disk-serial filter active");
                g_engine.profile.Active = 1;
            } else {
                EngLog(L"note - driver rejected the profile, serial unchanged");
            }
            CloseHandle(dev);
        } else {
            DWORD code = 0;
            std::wstring msg;
            if (InstallDriver(code, msg)) {
                EngLog(L"[OK] driver installed, disk-serial filter active");
                g_engine.profile.Active = 1;
            } else {
                EngLog(L"note - disk filter unavailable (" + std::to_wstring(code) +
                       L"), serial unchanged");
            }
        }
    }

    if (g_engine.extra[X_CLEAN]) {
        TraceReport r = CleanSelectedTraces(ActSelectedTraces(), false);
        ReportTraces(r, false);
    }

    // Seeded after the clean on purpose: the cleaner deletes the Sentry storage,
    // so the id has to be written once the deletion is done or it goes with it.
    {
        std::wstring s;
        if (SentrySeedIdentity(p, FindRobRunInstall(), s))
            EngLog(L"[OK] Sentry identity - " + s);
        else
            EngLog(L"note sentry: " + s);
    }

    EngLog(L"firmware IDs are in Settings for the manual DMIEDIT step");
    EngLog(L"done - close the game and launch it again");
    EngStatus(L"done - restart the game, no reboot required");
    return true;
}

void ActDiagnose()
{
    EngLog(L"--- diagnostics ---");

    if (!IsElevated())
        EngLog(L"cause: not elevated -> right-click the exe, Run as administrator");
    else
        EngLog(L"[OK] elevated");

    HANDLE dev = INVALID_HANDLE_VALUE;
    DWORD err = 0;
    if (OpenSpoofer(dev, err)) {
        SPOOF_PROFILE cur{};
        bool active = QueryProfile(dev, cur) && cur.Active;
        EngLog(active ? L"[OK] driver online, profile applied"
                      : L"[OK] driver online, no profile applied yet");
        CloseHandle(dev);
    } else {
        EngLog(L"note - driver offline: disk serial stays real, every other vector still applies");
    }

    std::wstring game = FindRobRunInstall();
    EngLog(game.empty() ? L"note - game folder not found, set it in Settings"
                        : L"[OK] game folder: " + game);

    const std::vector<TraceTarget> &targets = TraceTargets();
    int present = 0;
    for (const TraceTarget &t : targets) {
        if (t.kind == TRACE_REG || t.kind == TRACE_REGLM) {
            HKEY root = (t.kind == TRACE_REGLM) ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
            HKEY k = nullptr;
            if (RegOpenKeyExW(root, t.arg, 0, KEY_READ, &k) == ERROR_SUCCESS) {
                present++;
                RegCloseKey(k);
            }
        }
    }
    EngLog(L"[OK] registry trace keys still present: " + std::to_wstring(present) +
           L" of " + std::to_wstring(targets.size()) + L" targets total");

    int journals = 0;
    const wchar_t *names[] = { L"winid.dat", L"cu_software_kefir.dat",
                               L"lm_software_kefir.dat", L"wmi_bios.dat",
                               L"wmi_info.dat", L"tpm_quote.dat", L"tpm_ek.dat",
                               L"tpm_aik.dat", L"tpm_clear.dat", L"surf_vals.dat" };
    for (const wchar_t *n : names) {
        if (JournalExists(n))
            journals++;
    }
    EngLog(L"[OK] journals on disk: " + std::to_wstring(journals) + L" of " +
           std::to_wstring(sizeof(names) / sizeof(names[0])));

    {
        HKEY k = nullptr;
        bool quote = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                                   L"SYSTEM\\CurrentControlSet\\Services\\TPM\\PlatformQuoteKeys",
                                   0, KEY_READ, &k) == ERROR_SUCCESS;
        if (k)
            RegCloseKey(k);
        EngLog(quote ? L"[OK] TPM: quote key present - run Start to clear it"
                     : L"[OK] TPM: quote key cleared - re-provisions on next game launch");
    }

    {
        wchar_t product[128]{};
        DWORD cb = sizeof(product);
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"SYSTEM\\CurrentControlSet\\Control\\SystemInformation",
                          0, KEY_READ, &k) == ERROR_SUCCESS) {
            RegQueryValueExW(k, L"SystemProductName", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(product), &cb);
            RegCloseKey(k);
        }
        EngLog(product[0] ? L"[OK] WMI product string: " + std::wstring(product)
                          : L"note - WMI product string not written yet");
    }

    {
        wchar_t local[MAX_PATH]{};
        wchar_t profile[MAX_PATH]{};
        GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);

        const std::wstring global = std::wstring(local) + L"\\Sentry\\.installation";
        const std::wstring gamePath = std::wstring(profile) +
            L"\\AppData\\LocalLow\\Kefir\\Rob Run\\.installation";

        const bool hasGlobal = GetFileAttributesW(global.c_str()) != INVALID_FILE_ATTRIBUTES;
        const bool hasGame = GetFileAttributesW(gamePath.c_str()) != INVALID_FILE_ATTRIBUTES;

        if (hasGlobal || hasGame)
            EngLog(L"[OK] Sentry installation id present");
        else
            EngLog(L"note - Sentry id not seeded yet, run Start once the game is installed");
    }

    EngLog(L"note - Secure Boot and test signing are not touched by this build");

    std::vector<std::wstring> audit;
    SurfacesAudit(audit);
    for (const std::wstring &line : audit)
        EngLog(line);

    EngStatus(L"diagnostics complete");
}
