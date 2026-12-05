#include "usermode.h"
#include <shlobj.h>
#include <cctype>
#include <cwctype>
#include <string>
#include <vector>

/* Trace engine.
 *
 * Every path the game and its SDKs leave behind is described in one table so
 * the GUI can show the list, the cleaner can run a subset, and a new target
 * is one row rather than another branch in three places.
 *
 * Registry targets are journaled before deletion; files and temp directories
 * are not, because a backup of a crash dump or a prefetch entry is worthless
 * and would grow without bound. */

namespace {

constexpr wchar_t kSteamAppId[] = L"4262460";
constexpr int     kPurgeCap     = 20000;

std::wstring ReadTextFile(const std::wstring &path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return std::wstring();

    DWORD size = GetFileSize(h, nullptr);
    if (size == INVALID_FILE_SIZE || size > (8u << 20)) {
        CloseHandle(h);
        return std::wstring();
    }

    std::string buf(size, '\0');
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf.data(), size, &got, nullptr);
    CloseHandle(h);
    if (!ok)
        return std::wstring();

    buf.resize(got);
    std::wstring out;
    out.reserve(buf.size());
    for (char c : buf)
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    return out;
}

// VDF is a flat quoted-token tree. Every value worth reading is a quoted string,
// and backslashes arrive doubled, so the scanner unescapes as it goes.
std::vector<std::wstring> QuotedTokens(const std::wstring &text)
{
    std::vector<std::wstring> out;
    size_t i = 0;

    while (i < text.size()) {
        if (text[i] != L'"') {
            i++;
            continue;
        }

        size_t j = i + 1;
        std::wstring tok;
        while (j < text.size() && text[j] != L'"') {
            if (text[j] == L'\\' && j + 1 < text.size()) {
                tok.push_back(text[j + 1]);
                j += 2;
                continue;
            }
            tok.push_back(text[j]);
            j++;
        }
        out.push_back(tok);
        i = (j < text.size()) ? j + 1 : j;
    }
    return out;
}

bool LooksLikePath(const std::wstring &s)
{
    if (s.size() >= 3 && iswalpha(s[0]) && s[1] == L':' &&
        (s[2] == L'\\' || s[2] == L'/'))
        return true;
    if (s.size() > 2 && s[0] == L'\\' && s[1] == L'\\')
        return true;
    return false;
}

void AddUnique(std::vector<std::wstring> &v, const std::wstring &raw)
{
    if (raw.empty())
        return;

    // Steam writes SteamPath with forward slashes and VDF paths with doubled
    // backslashes; normalise before comparing or the same library lands twice.
    std::wstring p = raw;
    for (wchar_t &c : p) {
        if (c == L'/')
            c = L'\\';
    }
    while (p.size() > 3 && p.back() == L'\\')
        p.pop_back();

    for (const std::wstring &e : v) {
        if (_wcsicmp(e.c_str(), p.c_str()) == 0)
            return;
    }
    v.push_back(p);
}

// Expands the token form used by the target table. Unknown tokens are left
// alone so a broken row shows up as a missing path instead of C:\.
std::wstring ExpandPath(const wchar_t *templ)
{
    struct Token {
        const wchar_t *name;
        const KNOWNFOLDERID *id;   // null: environment only (no known folder)
        const wchar_t *env;
    };
    static const KNOWNFOLDERID kProfile = FOLDERID_Profile;
    static const KNOWNFOLDERID kLocal   = FOLDERID_LocalAppData;
    static const KNOWNFOLDERID kRoam    = FOLDERID_RoamingAppData;
    static const KNOWNFOLDERID kData    = FOLDERID_ProgramData;

    // There is no known folder for the temp directory; TEMP is authoritative.
    static const Token kTokens[] = {
        { L"{PROFILE}",     &kProfile, L"USERPROFILE" },
        { L"{LOCAL}",       &kLocal,   L"LOCALAPPDATA" },
        { L"{ROAM}",        &kRoam,    L"APPDATA" },
        { L"{TEMP}",        nullptr,   L"TEMP" },
        { L"{PROGRAMDATA}", &kData,    L"ProgramData" },
    };

    std::wstring out = templ;

    for (const Token &t : kTokens) {
        size_t pos = out.find(t.name);
        if (pos == std::wstring::npos)
            continue;

        std::wstring value;
        if (t.id) {
            wchar_t *known = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(*t.id, 0, nullptr, &known))) {
                value = known;
                CoTaskMemFree(known);
            }
        }
        if (value.empty()) {
            wchar_t buf[MAX_PATH]{};
            if (GetEnvironmentVariableW(t.env, buf, MAX_PATH))
                value = buf;
        }
        out.replace(pos, wcslen(t.name), value);
    }

    size_t windir = out.find(L"{WINDIR}");
    if (windir != std::wstring::npos) {
        wchar_t buf[MAX_PATH]{};
        GetWindowsDirectoryW(buf, MAX_PATH);
        out.replace(windir, 8, buf);
    }

    return out;
}

bool DeleteTreeRecursive(const std::wstring &path, int depth = 0)
{
    if (depth > 24)
        return false;

    std::wstring pattern = path + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);

    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                continue;
            // A junction under LocalLow would walk into a target that is not
            // part of the game's data; remove the link, do not follow it.
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                RemoveDirectoryW((path + L"\\" + fd.cFileName).c_str());
                continue;
            }

            std::wstring child = path + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteTreeRecursive(child, depth + 1);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) != FALSE;
}

// Some trace files are held open by a background Unity process. A delete that
// fails is retried through the reboot queue, which is the only way to remove a
// file with a live handle without a reboot right now.
bool DeleteOrSchedule(const std::wstring &path)
{
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(path.c_str()))
        return true;
    return MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) != FALSE;
}

void RemovePath(TraceReport &r, const std::wstring &path, const std::wstring &label, bool dryRun)
{
    if (path.empty())
        return;

    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        r.missing++;
        return;
    }

    if (dryRun) {
        r.lines.push_back(L"[DRY] " + label + L"  ->  " + path);
        r.removed++;
        return;
    }

    BOOL ok = false;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        ok = DeleteTreeRecursive(path);
    } else {
        ok = DeleteOrSchedule(path);
    }

    if (ok) {
        r.removed++;
        r.lines.push_back(L"[OK]  " + label);
    } else {
        r.failed++;
        r.lines.push_back(L"[ERR] " + label + L"  (" + std::to_wstring(GetLastError()) + L")");
    }
}

std::wstring JournalNameFor(const std::wstring &sub)
{
    std::wstring name = L"reg_";
    for (wchar_t c : sub) {
        if (c == L'\\' || c == L'/' || c == L' ' || c == L'{' || c == L'}')
            name.push_back(L'_');
        else
            name.push_back(static_cast<wchar_t>(towlower(c)));
    }
    name += L".dat";
    return name;
}

void RemoveRegTree(TraceReport &r, HKEY root, const wchar_t *sub, const wchar_t *label,
                   bool dryRun, const wchar_t *journalPrefix)
{
    HKEY probe = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &probe) != ERROR_SUCCESS) {
        r.missing++;
        return;
    }
    RegCloseKey(probe);

    if (dryRun) {
        r.lines.push_back(std::wstring(L"[DRY] ") + label);
        r.removed++;
        return;
    }

    // The journal is what makes "restore" exact. Without it a deleted Prefs
    // key cannot come back.
    std::wstring jname = std::wstring(journalPrefix) + JournalNameFor(sub);
    std::wstring jerr;
    bool journaled = JournalSaveRegistry(root, sub, jname.c_str(), jerr);

    LSTATUS st = RegDeleteTreeW(root, sub);
    if (st == ERROR_SUCCESS) {
        r.removed++;
        r.lines.push_back(std::wstring(L"[OK]  ") + label +
                          (journaled ? L"  (journaled)" : L"  (no journal)"));
    } else {
        r.failed++;
        r.lines.push_back(std::wstring(L"[ERR] ") + label + L"  (" +
                          std::to_wstring(static_cast<long long>(st)) + L")");
    }
}

std::wstring SettingsFile()
{
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);

    std::wstring p(buf);
    size_t slash = p.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        p.resize(slash);

    return p + L"\\rob_run_path.txt";
}

// Purge the contents of a temp directory without removing the directory
// itself. Reparse points are skipped so a junction cannot walk off-target.
void PurgeTempDir(TraceReport &r, const std::wstring &dir, bool dryRun,
                  const wchar_t *fileMask = nullptr)
{
    if (dir.empty() || GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        r.missing++;
        return;
    }

    std::wstring pattern = fileMask ? dir + L"\\" + fileMask : dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        r.missing++;
        return;
    }

    int seen = 0;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            continue;
        if (++seen > kPurgeCap)
            break;

        std::wstring full = dir + L"\\" + fd.cFileName;
        if (dryRun) {
            r.lines.push_back(L"[DRY] temp -> " + full);
            r.removed++;
            continue;
        }

        BOOL ok;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ok = DeleteTreeRecursive(full);
        } else {
            ok = DeleteOrSchedule(full);
        }

        if (ok) {
            r.removed++;
        } else {
            // Files held open by a running process are expected; keep count honest.
            r.failed++;
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

void PurgeSteamCloud(TraceReport &r, bool dryRun)
{
    bool any = false;

    for (const std::wstring &root : SteamRoots()) {
        std::wstring userdata = root + L"\\userdata";
        std::wstring pattern = userdata + L"\\*";
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE)
            continue;

        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                continue;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                continue;

            std::wstring appDir = userdata + L"\\" + fd.cFileName + L"\\" + kSteamAppId;
            if (GetFileAttributesW(appDir.c_str()) == INVALID_FILE_ATTRIBUTES)
                continue;

            any = true;
            RemovePath(r, appDir,
                       std::wstring(L"Steam cloud cache (") + fd.cFileName + L")", dryRun);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    if (!any)
        r.missing++;
}

} // namespace

const std::vector<TraceTarget> &TraceTargets(void)
{
    static const std::vector<TraceTarget> kTargets = {
        { L"LocalLow\\Kefir",       L"DevToDev database, previous device id",     TRACE_PATH,  L"{PROFILE}\\AppData\\LocalLow\\Kefir",        nullptr,  true  },
        { L"LocalLow\\Unity",       L"Unity player cache and logs",               TRACE_PATH,  L"{PROFILE}\\AppData\\LocalLow\\Unity",        nullptr,  true  },
        { L"LocalLow\\Temp",        L"Unity temp inside LocalLow",                TRACE_PATH,  L"{PROFILE}\\AppData\\LocalLow\\Temp",         nullptr,  true  },
        { L"Kefir registry",        L"HKCU\\Software\\Kefir (Unity PlayerPrefs)",  TRACE_REG,   L"Software\\Kefir",                            nullptr,  true  },
        { L"Unity registry",        L"HKCU\\Software\\Unity (all keys)",           TRACE_REG,   L"Software\\Unity",                            nullptr,  false },
        { L"Unity graphics key",    L"HKCU\\Software\\Unity\\UnityGraphicsQuality", TRACE_REG, L"Software\\Unity\\UnityGraphicsQuality",      nullptr,  false },
        { L"Kefir machine key",     L"HKLM\\SOFTWARE\\Kefir",                      TRACE_REGLM, L"SOFTWARE\\Kefir",                            nullptr,  false },
        { L"Prefetch",              L"%WINDIR%\\Prefetch\\*.pf launch traces",     TRACE_PURGE, L"{WINDIR}\\Prefetch",                         L"*.pf",  true  },
        { L"User temp",             L"%TEMP% contents",                            TRACE_PURGE, L"{TEMP}",                                     nullptr,  true  },
        { L"Local temp",            L"%LOCALAPPDATA%\\Temp contents",              TRACE_PURGE, L"{LOCAL}\\Temp",                              nullptr,  true  },
        { L"Windows temp",          L"%WINDIR%\\Temp contents",                    TRACE_PURGE, L"{WINDIR}\\Temp",                             nullptr,  true  },
        { L"Sentry roaming",        L"%APPDATA%\\Sentry installation id",          TRACE_PATH,  L"{ROAM}\\Sentry",                             nullptr,  true  },
        { L"Sentry local",          L"%LOCALAPPDATA%\\Sentry",                     TRACE_PATH,  L"{LOCAL}\\Sentry",                            nullptr,  true  },
        { L"EOS storage",           L"Epic Online Services device ids",            TRACE_PATH,  L"{LOCAL}\\EpicOnlineServices",                nullptr,  true  },
        { L"EOS alternate",         L"Epic Online Services (spaced path)",         TRACE_PATH,  L"{LOCAL}\\Epic Online Services",              nullptr,  true  },
        { L"Unity analytics",       L"%LOCALAPPDATA%\\Unity\\Analytics",           TRACE_PATH,  L"{LOCAL}\\Unity\\Analytics",                  nullptr,  true  },
        { L"Unity persistent",      L"%LOCALAPPDATA%\\Unity\\UnityAnalytics",      TRACE_PATH,  L"{LOCAL}\\Unity\\UnityAnalytics",             nullptr,  true  },
        { L"Unity roaming",         L"%APPDATA%\\Unity",                           TRACE_PATH,  L"{ROAM}\\Unity",                              nullptr,  false },
        { L"Unity program data",    L"%PROGRAMDATA%\\Unity",                       TRACE_PATH,  L"{PROGRAMDATA}\\Unity",                       nullptr,  false },
        { L"Unity cache",           L"%LOCALAPPDATA%\\Unity\\cache",               TRACE_PATH,  L"{LOCAL}\\Unity\\cache",                      nullptr,  false  },
        { L"Kefir local",           L"%LOCALAPPDATA%\\Kefir leftovers",            TRACE_PATH,  L"{LOCAL}\\Kefir",                             nullptr,  true  },
        { L"Kefir roaming",         L"%APPDATA%\\Kefir leftovers",                 TRACE_PATH,  L"{ROAM}\\Kefir",                              nullptr,  true  },
        { L"Crash dumps",           L"%LOCALAPPDATA%\\CrashDumps",                 TRACE_PATH,  L"{LOCAL}\\CrashDumps",                        nullptr,  true  },
        { L"Steam cloud cache",     L"userdata\\<id>\\4262460 per account",        TRACE_STEAM, L"",                                           nullptr,  true  },
    };
    return kTargets;
}

TraceReport CleanSelectedTraces(const std::vector<uint32_t> &enabled, bool dryRun)
{
    TraceReport r;
    const std::vector<TraceTarget> &all = TraceTargets();

    for (uint32_t idx : enabled) {
        if (idx >= all.size())
            continue;

        const TraceTarget &t = all[idx];
        switch (t.kind) {
        case TRACE_PATH: {
            std::wstring path = ExpandPath(t.arg);
            RemovePath(r, path, t.label, dryRun);
            break;
        }
        case TRACE_PURGE: {
            std::wstring path = ExpandPath(t.arg);
            PurgeTempDir(r, path, dryRun, t.mask);
            break;
        }
        case TRACE_REG:
            RemoveRegTree(r, HKEY_CURRENT_USER, t.arg, t.label, dryRun, L"cu_");
            break;
        case TRACE_REGLM:
            RemoveRegTree(r, HKEY_LOCAL_MACHINE, t.arg, t.label, dryRun, L"lm_");
            break;
        case TRACE_STEAM:
            PurgeSteamCloud(r, dryRun);
            break;
        }
    }

    return r;
}

bool RestoreTraceRegistryJournals(std::wstring &err)
{
    int restored = 0;
    for (const TraceTarget &t : TraceTargets()) {
        if (t.kind != TRACE_REG && t.kind != TRACE_REGLM)
            continue;

        bool lm = (t.kind == TRACE_REGLM);
        std::wstring name = (lm ? L"lm_" : L"cu_") + JournalNameFor(t.arg);
        if (!JournalExists(name.c_str()))
            continue;

        std::wstring e;
        if (JournalRestoreRegistry(lm ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
                                   name.c_str(), e))
            restored++;
        else
            err += t.label;
    }

    if (restored == 0) {
        err = L"no registry journals to restore";
        return false;
    }
    return true;
}

std::vector<std::wstring> SteamRoots()
{
    std::vector<std::wstring> roots;

    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        wchar_t buf[MAX_PATH]{};
        DWORD cb = sizeof(buf);
        DWORD type = 0;
        if (RegQueryValueExW(k, L"SteamPath", nullptr, &type,
                             reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS && type == REG_SZ) {
            AddUnique(roots, buf);
        }
        RegCloseKey(k);
    }

    HKEY lm = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\WOW6432Node\\Valve\\Steam", 0, KEY_READ, &lm) == ERROR_SUCCESS) {
        wchar_t buf[MAX_PATH]{};
        DWORD cb = sizeof(buf);
        DWORD type = 0;
        if (RegQueryValueExW(lm, L"InstallPath", nullptr, &type,
                             reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS && type == REG_SZ) {
            AddUnique(roots, buf);
        }
        RegCloseKey(lm);
    }

    const wchar_t *fallbacks[] = {
        L"C:\\Program Files (x86)\\Steam",
        L"C:\\Program Files\\Steam",
        L"D:\\Steam",
        L"D:\\SteamLibrary",
        L"E:\\Steam",
        L"E:\\SteamLibrary",
    };
    for (const wchar_t *f : fallbacks)
        AddUnique(roots, f);

    std::vector<std::wstring> out;
    for (const std::wstring &r : roots) {
        if (GetFileAttributesW(r.c_str()) != INVALID_FILE_ATTRIBUTES)
            out.push_back(r);
    }
    return out;
}

std::vector<std::wstring> SteamLibraries()
{
    std::vector<std::wstring> libs;

    for (const std::wstring &root : SteamRoots()) {
        AddUnique(libs, root);

        const wchar_t *rel[] = {
            L"\\steamapps\\libraryfolders.vdf",
            L"\\config\\libraryfolders.vdf",
        };

        for (const wchar_t *r : rel) {
            std::wstring text = ReadTextFile(root + r);
            if (text.empty())
                continue;

            for (std::wstring tok : QuotedTokens(text)) {
                if (!LooksLikePath(tok))
                    continue;
                for (wchar_t &ch : tok) {
                    if (ch == L'/')
                        ch = L'\\';
                }
                AddUnique(libs, tok);
            }
        }
    }

    std::vector<std::wstring> out;
    for (const std::wstring &l : libs) {
        if (GetFileAttributesW(l.c_str()) != INVALID_FILE_ATTRIBUTES)
            out.push_back(l);
    }
    return out;
}

std::wstring LoadGamePath(void)
{
    std::wstring t = ReadTextFile(SettingsFile());
    while (!t.empty() && (t.back() == L'\r' || t.back() == L'\n' ||
                          t.back() == L' '  || t.back() == L'\t'))
        t.pop_back();
    return t;
}

void SaveGamePath(const std::wstring &path)
{
    HANDLE h = CreateFileW(SettingsFile().c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;

    std::string ascii;
    ascii.reserve(path.size());
    for (wchar_t c : path)
        ascii.push_back(static_cast<char>(c));

    DWORD wrote = 0;
    WriteFile(h, ascii.data(), static_cast<DWORD>(ascii.size()), &wrote, nullptr);
    CloseHandle(h);
}

std::wstring FindRobRunInstall(void)
{
    std::wstring saved = LoadGamePath();
    if (!saved.empty() && GetFileAttributesW(saved.c_str()) != INVALID_FILE_ATTRIBUTES)
        return saved;

    for (const std::wstring &lib : SteamLibraries()) {
        std::wstring direct = lib + L"\\steamapps\\common\\Rob Run";
        if (GetFileAttributesW(direct.c_str()) != INVALID_FILE_ATTRIBUTES)
            return direct;

        // The manifest carries the real install folder name, so a renamed
        // directory or a localised build still resolves.
        std::wstring manifest = lib + L"\\steamapps\\appmanifest_" + kSteamAppId + L".acf";
        std::wstring text = ReadTextFile(manifest);
        if (text.empty())
            continue;

        std::vector<std::wstring> toks = QuotedTokens(text);
        for (size_t i = 0; i + 1 < toks.size(); i++) {
            if (_wcsicmp(toks[i].c_str(), L"installdir") == 0) {
                std::wstring dir = lib + L"\\steamapps\\common\\" + toks[i + 1];
                if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES)
                    return dir;
            }
        }
    }
    return std::wstring();
}

TraceReport CleanRobRunTraces(bool dryRun)
{
    std::vector<uint32_t> everything;
    for (uint32_t i = 0; i < TraceTargets().size(); i++)
        everything.push_back(i);
    return CleanSelectedTraces(everything, dryRun);
}
