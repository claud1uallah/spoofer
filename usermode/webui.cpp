// Web front end. A borderless window hosts WebView2, which loads the page in
// ui/ served from the exe's own resources over a fake https origin. Everything
// the page can ask for lands on the action layer in actions.cpp, so the page
// and the classic window never disagree about what a button does.
//
// Threading:
//   UI thread   owns the window, the controller and every WebView2 call.
//   worker      runs one action at a time and queues log lines.
// Host -> page traffic is queued and flushed on the UI thread, so the page
// keeps animating in its own process while an action runs.

#include "frontend.h"
#include "actions.h"
#include "usermode.h"
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <wrl.h>
#include <atomic>
#include <mutex>
#include <deque>
#include <thread>
#include <string>
#include <vector>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;

namespace {

// --timing writes the launch milestones to %TEMP%\fav-timing.txt. Declared up
// here because the very first message from the page marks the end of the start.
void MarkTiming(const wchar_t *what);

constexpr int  kWinW = 1000;
constexpr int  kWinH = 700;
constexpr int  kMinW = 720;
constexpr int  kMinH = 580;
constexpr UINT WM_APP_CMD  = WM_APP + 1;   // drain commands from the page
constexpr UINT WM_APP_LOG  = WM_APP + 2;   // drain queued page messages
constexpr UINT WM_APP_DONE = WM_APP + 3;   // worker finished

constexpr int RES_HTML = 100;
constexpr int RES_CSS  = 101;
constexpr int RES_JS   = 102;
constexpr int RES_LOGO = 103;

HWND  g_hwnd    = nullptr;
bool  g_ready   = false;   // controller and page up
bool  g_failed  = false;   // no runtime / environment refused
bool  g_autoRun = false;   // --auto: press start once the page is up
bool  g_selfTest = false;  // --selftest: prove the page and the bridge loaded
bool  g_pathProbed = false; // one game-folder answer per session, first thing
std::wstring g_clickId;     // --click=btn-diagnose: press that button, then report
std::wstring g_startView;  // --cleaner / --settings: open on that page
std::atomic<bool> g_busy{ false };

ComPtr<ICoreWebView2Environment> g_env;
ComPtr<ICoreWebView2Controller>  g_ctrl;
ComPtr<ICoreWebView2>            g_web;

std::wstring g_uiDir;   // extracted page folder, served as https://fav.local/

EventRegistrationToken g_tokMessage{};

std::mutex               g_qLock;
std::deque<std::wstring> g_cmds;
std::deque<std::wstring> g_logs;

/* ------------------------------------------------------------- json out --- */

std::wstring JsonEscape(const std::wstring &s)
{
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t c : s) {
        switch (c) {
        case L'"':  out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\n': out += L"\\n";  break;
        case L'\r': out += L"\\r";  break;
        case L'\t': out += L"\\t";  break;
        default:
            if (c < 0x20) {
                wchar_t buf[8];
                swprintf_s(buf, L"\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(c);
            }
        }
    }
    return out;
}

const wchar_t *KindFor(const std::wstring &line)
{
    if (line.rfind(L"[ERR]", 0) == 0 || line.rfind(L"error", 0) == 0 ||
        line.rfind(L"cause:", 0) == 0)
        return L"err";
    if (line.rfind(L"[OK]", 0) == 0)
        return L"ok";
    if (line.rfind(L"note", 0) == 0 || line.rfind(L"===", 0) == 0)
        return L"note";
    if (line.rfind(L"preview", 0) == 0)
        return L"dry";
    return L"";
}

void QueueMessage(const std::wstring &json)
{
    {
        std::lock_guard<std::mutex> lock(g_qLock);
        g_logs.push_back(json);
        if (g_logs.size() > 400)
            g_logs.pop_front();
    }
    if (g_hwnd)
        PostMessageW(g_hwnd, WM_APP_LOG, 0, 0);
}

void QueueLog(const std::wstring &text)
{
    QueueMessage(L"{\"type\":\"log\",\"kind\":\"" + std::wstring(KindFor(text)) +
                 L"\",\"text\":\"" + JsonEscape(text) + L"\"}");
}

void QueueStatus(const std::wstring &text)
{
    QueueMessage(L"{\"type\":\"status\",\"text\":\"" + JsonEscape(text) + L"\"}");
}

/* `chain` tells the page whether this busy window belongs to the five-bar
 * spoof chain. A clean or a diagnose also blocks the buttons, but it must not
 * paint the chain green - that panel reports the spoof run and nothing else. */
void QueueBusy(bool busy, bool chain)
{
    QueueMessage(std::wstring(L"{\"type\":\"busy\",\"value\":") +
                 (busy ? L"true" : L"false") +
                 (chain ? L",\"chain\":true}" : L",\"chain\":false}"));
}

bool ReadResource(int id, std::string &out)
{    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res)
        return false;
    HGLOBAL mem = LoadResource(nullptr, res);
    if (!mem)
        return false;
    const char *data = static_cast<const char *>(LockResource(mem));
    const DWORD size = SizeofResource(nullptr, res);
    if (!data || !size)
        return false;
    out.assign(data, data + size);
    return true;
}

/* -------------------------------------------------------------- json in --- */

std::wstring JsonStr(const std::wstring &json, const wchar_t *key)
{
    const std::wstring pat = L"\"" + std::wstring(key) + L"\"";
    size_t p = json.find(pat);
    if (p == std::wstring::npos)
        return L"";
    p = json.find(L':', p + pat.size());
    if (p == std::wstring::npos)
        return L"";
    p++;
    while (p < json.size() && iswspace(json[p]))
        p++;
    if (p >= json.size() || json[p] != L'"')
        return L"";

    std::wstring out;
    for (p++; p < json.size(); p++) {
        const wchar_t c = json[p];
        if (c == L'\\' && p + 1 < json.size()) {
            const wchar_t n = json[++p];
            if (n == L'n')      out.push_back(L'\n');
            else if (n == L't') out.push_back(L'\t');
            else if (n == L'r') out.push_back(L'\r');
            else                out.push_back(n);
            continue;
        }
        if (c == L'"')
            break;
        out.push_back(c);
    }
    return out;
}

bool JsonBool(const std::wstring &json, const wchar_t *key)
{
    const std::wstring pat = L"\"" + std::wstring(key) + L"\"";
    const size_t p = json.find(pat);
    if (p == std::wstring::npos)
        return false;
    const size_t t = json.find(L"true", p);
    if (t == std::wstring::npos)
        return false;
    const size_t f = json.find(L"false", p);
    return f == std::wstring::npos || t < f;
}

// A missing key and an empty list are different things: the page sends the
// vector list only when it changes, so an action that carries just targets must
// leave the vectors alone instead of clearing them.
bool JsonHasArray(const std::wstring &json, const wchar_t *key)
{
    const std::wstring pat = L"\"" + std::wstring(key) + L"\"";
    const size_t p = json.find(pat);
    if (p == std::wstring::npos)
        return false;
    return json.find(L'[', p) != std::wstring::npos;
}

std::vector<int> JsonIntArray(const std::wstring &json, const wchar_t *key)
{
    std::vector<int> out;
    const std::wstring pat = L"\"" + std::wstring(key) + L"\"";
    size_t p = json.find(pat);
    if (p == std::wstring::npos)
        return out;
    p = json.find(L'[', p);
    if (p == std::wstring::npos)
        return out;

    long long cur = 0;
    bool inNum = false;
    for (p++; p < json.size() && json[p] != L']'; p++) {
        const wchar_t c = json[p];
        if (c >= L'0' && c <= L'9') {
            cur = cur * 10 + (c - L'0');
            inNum = true;
        } else if (inNum) {
            out.push_back(static_cast<int>(cur));
            cur = 0;
            inNum = false;
        }
    }
    if (inNum)
        out.push_back(static_cast<int>(cur));
    return out;
}

std::vector<std::wstring> JsonStrArray(const std::wstring &json, const wchar_t *key)
{
    std::vector<std::wstring> out;
    const std::wstring pat = L"\"" + std::wstring(key) + L"\"";
    size_t p = json.find(pat);
    if (p == std::wstring::npos)
        return out;
    p = json.find(L'[', p);
    if (p == std::wstring::npos)
        return out;

    bool inStr = false;
    std::wstring cur;
    for (p++; p < json.size(); p++) {
        const wchar_t c = json[p];
        if (inStr) {
            if (c == L'"') {
                out.push_back(cur);
                cur.clear();
                inStr = false;
            } else {
                cur.push_back(c);
            }
        } else if (c == L'"') {
            inStr = true;
        } else if (c == L']') {
            break;
        }
    }
    return out;
}

/* ------------------------------------------------------------ host state -- */

std::wstring BuildState()
{
    std::wstring out = L"{\"type\":\"state\",";
    out += std::wstring(L"\"elevated\":") + (IsElevated() ? L"true" : L"false") + L",";

    bool driver = false;
    HANDLE dev = INVALID_HANDLE_VALUE;
    DWORD err = 0;
    if (OpenSpoofer(dev, err)) {
        SPOOF_PROFILE cur{};
        driver = QueryProfile(dev, cur) && cur.Active != 0;
        CloseHandle(dev);
    }
    out += std::wstring(L"\"driver\":") + (driver ? L"true" : L"false") + L",";
    out += L"\"gamePath\":\"" + JsonEscape(LoadGamePath()) + L"\",";
    out += L"\"drive\":\"" + std::wstring(1, g_engine.volumeDrive) + L"\",";
    out += std::wstring(L"\"autoStart\":") + (g_engine.autoStart ? L"true" : L"false") + L",";
    out += L"\"fwUuid\":\"" + JsonEscape(g_engine.fwUuid) + L"\",";
    out += L"\"fwCpu\":\"" + JsonEscape(g_engine.fwCpu) + L"\",";

    out += L"\"vectors\":[";
    for (int i = 0; i < V_COUNT; i++) {
        if (i)
            out += L",";
        out += std::wstring(L"{\"on\":") + (g_engine.toggles[i] ? L"true" : L"false") +
               L",\"label\":\"" + JsonEscape(ActVectorLabel(i)) + L"\"," +
               L"\"value\":\"" + JsonEscape(ActVectorValue(i)) + L"\"}";
    }
    out += L"],";

    const std::vector<TraceTarget> &targets = TraceTargets();
    // Every target is on until somebody turns one off - the first thing a
    // person sees is a full cleaner, not two rows already switched away.
    if (g_engine.traceOn.size() != targets.size())
        g_engine.traceOn.assign(targets.size(), true);

    out += L"\"targets\":[";
    for (size_t i = 0; i < targets.size(); i++) {
        if (i)
            out += L",";
        const bool on = g_engine.traceOn[i];
        out += std::wstring(L"{\"on\":") + (on ? L"true" : L"false") +
               L",\"label\":\"" + JsonEscape(targets[i].label) + L"\"," +
               L"\"detail\":\"" + JsonEscape(targets[i].detail) + L"\"}";
    }
    out += L"]}";
    return out;
}

void PushState()
{
    QueueMessage(BuildState());
}

/* --------------------------------------------------------------- actions -- */

void ApplyVectorsFromPage(const std::vector<std::wstring> &ids)
{
    static const struct { const wchar_t *id; int v; } kMap[] = {
        { L"disk", V_DISK }, { L"unlink", V_UNLINK }, { L"guid", V_GUID },
        { L"smbios", V_SMBIOS }, { L"mac", V_MAC }, { L"volume", V_VOLUME },
        { L"tpm", V_TPM },
    };

    for (int i = 0; i < V_COUNT; i++)
        g_engine.toggles[i] = false;
    for (const std::wstring &id : ids) {
        for (const auto &m : kMap) {
            if (id == m.id)
                g_engine.toggles[m.v] = true;
        }
    }
}

void ApplyTargetsFromPage(const std::vector<int> &picked)
{
    const std::vector<TraceTarget> &targets = TraceTargets();
    g_engine.traceOn.assign(targets.size(), false);
    for (int i : picked) {
        if (i >= 0 && static_cast<size_t>(i) < targets.size())
            g_engine.traceOn[static_cast<size_t>(i)] = true;
    }
}

void RunCommand(const std::wstring &cmd)
{
    const bool chain = (cmd == L"start");
    QueueBusy(true, chain);

    if (cmd == L"start")            ActStart();
    else if (cmd == L"clean")       ActClean(false);
    else if (cmd == L"preview")     ActClean(true);
    else if (cmd == L"restore-reg") ActRestoreReg();
    else if (cmd == L"restore-all") ActRestoreAll();
    else if (cmd == L"reset")       ActResetOptions();
    else if (cmd == L"diagnose")    ActDiagnose();
    else if (cmd == L"regen-fw")    ActRegenerateFirmware();
    else
        QueueLog(L"error - unknown command from the page: " + cmd);

    QueueBusy(false, chain);
    if (g_hwnd)
        PostMessageW(g_hwnd, WM_APP_DONE, 0, 0);
}

// Runs on a worker: the Steam library walk touches the disk, and the window has
// to stay live while it happens. One answer, then the path is on the Settings
// page and in the console before the person presses anything.
void ProbeGamePath()
{
    const std::wstring saved = LoadGamePath();

    if (!saved.empty() && PathFileExistsW(saved.c_str())) {
        QueueLog(L"[OK] Rob Run located: " + saved);
    } else {
        const std::wstring found = FindRobRunInstall();
        if (!found.empty()) {
            SaveGamePath(found);
            QueueLog(L"[OK] Rob Run located: " + found);
        } else if (saved.empty()) {
            QueueLog(L"note - Rob Run not found, press Find in Settings");
        } else {
            QueueLog(L"note - saved path is gone: " + saved + L" - press Find in Settings");
        }
    }

    if (g_hwnd)
        PostMessageW(g_hwnd, WM_APP_DONE, 0, 0);
}

void DispatchPageMessage(const std::wstring &json)
{
    const std::wstring cmd = JsonStr(json, L"cmd");
    if (cmd.empty())
        return;

    if (cmd == L"ready") {
        MarkTiming(L"page ready");
        PushState();
        if (g_autoRun) {
            g_autoRun = false;
            PostMessageW(g_hwnd, WM_APP_CMD, 1, 0);
        }
        // One straight answer about the game folder, printed before anything
        // else runs - the same line the GDI window has always opened with.
        if (!g_pathProbed) {
            g_pathProbed = true;
            std::thread(ProbeGamePath).detach();
        }
        return;
    }

    if (cmd == L"vectors") {
        // Live sync: the page tells the host what is ticked as soon as it is
        // ticked, so Start always runs exactly what the person sees.
        ApplyVectorsFromPage(JsonStrArray(json, L"vectors"));
        return;
    }

    if (cmd == L"targets") {
        ApplyTargetsFromPage(JsonIntArray(json, L"targets"));
        return;
    }

    if (cmd == L"drag") {
        // The page has no native frame; the top bar hands the drag to Windows.
        ReleaseCapture();
        SendMessageW(g_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return;
    }

    if (cmd == L"mintab") {
        ShowWindow(g_hwnd, SW_MINIMIZE);
        return;
    }

    if (cmd == L"closetab") {
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        return;
    }

    if (cmd == L"copy") {
        const std::wstring what = JsonStr(json, L"what");
        const std::wstring text = (what == L"cpu") ? g_engine.fwCpu : g_engine.fwUuid;
        if (OpenClipboard(g_hwnd)) {
            EmptyClipboard();
            HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
            if (mem) {
                wchar_t *dst = static_cast<wchar_t *>(GlobalLock(mem));
                if (dst) {
                    memcpy(dst, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
                    GlobalUnlock(mem);
                    SetClipboardData(CF_UNICODETEXT, mem);
                } else {
                    GlobalFree(mem);
                }
            }
            CloseClipboard();
        }
        QueueStatus(L"copied to clipboard");
        return;
    }

    if (cmd == L"drive") {
        const std::wstring v = JsonStr(json, L"value");
        if (!v.empty() && iswalpha(v[0]))
            g_engine.volumeDrive = towupper(v[0]);
        QueueLog(std::wstring(L"boot volume: ") + g_engine.volumeDrive + L":");
        QueueStatus(std::wstring(L"boot volume: ") + g_engine.volumeDrive + L":");
        PushState();
        return;
    }

    if (cmd == L"autostart") {
        g_engine.autoStart = JsonBool(json, L"value");
        const bool ok = SetDriverAutoStart(g_engine.autoStart);
        if (ok)
            QueueLog(g_engine.autoStart ? L"[OK] service start type: AUTO_START"
                                        : L"[OK] service start type: DEMAND_START");
        else
            QueueLog(L"error - could not change service start type");
        PushState();
        return;
    }

    if (cmd == L"path-set") {
        IFileOpenDialog *dlg = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&dlg)))) {
            QueueLog(L"error - folder picker unavailable");
            return;
        }

        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        dlg->SetTitle(L"Select the Rob Run folder");

        if (SUCCEEDED(dlg->Show(g_hwnd))) {
            IShellItem *item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    SaveGamePath(path);
                    QueueLog(L"[OK] game folder: " + std::wstring(path));
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dlg->Release();
        PushState();
        return;
    }

    if (cmd == L"path-clear") {
        SaveGamePath(L"");
        QueueLog(L"[OK] saved game path cleared");
        PushState();
        return;
    }

    if (cmd == L"find-path") {
        const std::wstring found = FindRobRunInstall();
        if (!found.empty()) {
            SaveGamePath(found);
            QueueLog(L"[OK] game folder: " + found);
        } else {
            QueueLog(L"note - game folder not found, use Set to pick it once");
        }
        PushState();
        return;
    }

    // Everything that touches the machine reads the page's current selection
    // first, then runs on the worker. A message that carries only one of the
    // two lists leaves the other one untouched.
    if (JsonHasArray(json, L"vectors"))
        ApplyVectorsFromPage(JsonStrArray(json, L"vectors"));
    if (JsonHasArray(json, L"targets"))
        ApplyTargetsFromPage(JsonIntArray(json, L"targets"));

    if (g_busy.exchange(true)) {
        QueueLog(L"note - one action at a time, wait for this one");
        return;
    }
    std::thread([](std::wstring c) {
        RunCommand(c);
        g_busy = false;
    }, cmd).detach();
}

/* --------------------------------------------------------------- webview -- */

// A browser engine on a cold start spends its first second on things this page
// never uses: component updates, sync, breakpad, background networking, the
// Edge first-run pages. Turning them off is the difference a person feels.
ComPtr<ICoreWebView2EnvironmentOptions> MakeEnvOptions()
{
    ComPtr<CoreWebView2EnvironmentOptions> opts = Make<CoreWebView2EnvironmentOptions>();
    if (!opts)
        return nullptr;

    opts->put_AdditionalBrowserArguments(
        L"--no-first-run --no-default-browser-check --disable-sync "
        L"--disable-background-networking --disable-component-update "
        L"--disable-breakpad --disable-domain-reliability "
        L"--disable-client-side-phishing-detection "
        L"--disable-features=msWebOOUI,msPdfOOUI,msSmartScreenProtection,"
        L"Translate,OptimizationHints,CalculateNativeWinOcclusion");
    return opts;
}

// The page ships inside the exe. It has to exist as files for the virtual host
// mapping, so it is written beside the journals once per build. The comparison
// is by content: a version bump can keep the byte length and then a stale page
// from the previous exe would survive the upgrade.
bool FileMatches(const std::wstring &path, const std::string &body)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;

    std::string have(body.size(), '\0');
    DWORD got = 0;
    const BOOL ok = ReadFile(h, have.data(), static_cast<DWORD>(have.size()), &got, nullptr);
    CloseHandle(h);
    return ok && got == have.size() && have == body;
}

bool ExtractUi(const std::wstring &uiDir)
{
    CreateDirectoryW(uiDir.c_str(), nullptr);

    struct { int id; const wchar_t *name; } kFiles[] = {
        { RES_HTML, L"index.html" },
        { RES_CSS,  L"style.css"  },
        { RES_JS,   L"app.js"     },
        { RES_LOGO, L"fav-logo.png" },
    };

    for (const auto &f : kFiles) {
        std::string body;
        if (!ReadResource(f.id, body))
            return false;

        const std::wstring path = uiDir + L"\\" + f.name;

        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
            const ULONGLONG have = (static_cast<ULONGLONG>(info.nFileSizeHigh) << 32) |
                                   info.nFileSizeLow;
            // Byte compare, not size: a version bump can leave the length identical
            // and then the old page survives the upgrade.
            if (have == body.size() && FileMatches(path, body))
                continue;
        }

        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;

        DWORD wrote = 0;
        const BOOL ok = WriteFile(h, body.data(), static_cast<DWORD>(body.size()), &wrote, nullptr);
        CloseHandle(h);
        if (!ok || wrote != body.size())
            return false;
    }
    return true;
}

void FlushLogs()
{
    std::deque<std::wstring> batch;
    {
        std::lock_guard<std::mutex> lock(g_qLock);
        batch.swap(g_logs);
    }
    if (!g_web)
        return;
    for (const std::wstring &m : batch)
        g_web->PostWebMessageAsJson(m.c_str());
}

void UpdateBounds()
{
    if (!g_ctrl || !g_hwnd)
        return;
    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    g_ctrl->put_Bounds(rc);
}

// --selftest: drive the page the way a person would and write down what came
// back. It proves the page, the stylesheet, the bridge, the engine and the log
// sink in one pass without changing a single identity value.
// --timing: writes the launch milestones to %TEMP%\fav-timing.txt so a cold
// start can be measured instead of guessed at.
bool g_timing = false;
ULONGLONG g_t0 = 0;

void MarkTiming(const wchar_t *what)
{
    if (!g_timing)
        return;
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring path = std::wstring(tmp) + L"fav-timing.txt";
    FILE *f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"a, ccs=UTF-8") == 0 && f) {
        fwprintf(f, L"%6llu ms  %s\n",
                 static_cast<unsigned long long>(GetTickCount64() - g_t0), what);
        fclose(f);
    }
}

void SelfTestProbe();

void RunSelfTest()
{
    // Click Preview: runs the trace scan on the worker, logs through the sink,
    // and returns through the bridge. Nothing is deleted. With --click=<id> the
    // same harness presses whatever button is named, so every action can be
    // driven without a person at the mouse.
    const std::wstring target = g_clickId.empty() ? L"btn-preview" : g_clickId;
    const std::wstring js =
        L"(function(){"
        L"var n=0,t=setInterval(function(){"
        L"var b=document.getElementById('" + target + L"');"
        L"if(b){clearInterval(t);b.click();}else if(++n>80){clearInterval(t);}"
        L"},100);return 'armed';})()";

    g_web->ExecuteScript(
        js.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [](HRESULT, LPCWSTR) -> HRESULT {
                if (g_hwnd)
                    SetTimer(g_hwnd, 2, g_clickId.empty() ? 2600 : 8000, nullptr);
                return S_OK;
            }).Get());
}

void SelfTestProbe()
{
    static const wchar_t *kProbe =
        L"(function(){var b=document.getElementById('console-body');"
        L"var r={title:document.title,"
        L"nav:document.querySelectorAll('.nav-item').length,"
        L"vectors:document.querySelectorAll('.vector').length,"
        L"targets:document.querySelectorAll('.target').length,"
        L"host:!!(window.chrome&&window.chrome.webview),"
        L"vectorsOn:document.querySelectorAll('[data-vector]:checked').length,"
        L"targetsOn:document.querySelectorAll('[data-target]:checked').length,"
        L"elevation:document.getElementById('pill-elevation').textContent.trim(),"
        L"sheets:document.styleSheets.length,"
        L"state:document.getElementById('console-state').textContent,"
        L"lines:b.children.length,"
        L"tail:(function(){var a=[];for(var i=Math.max(0,b.children.length-8);"
        L"i<b.children.length;i++)a.push(b.children[i].innerText.replace(/\\s+/g,' ').trim());"
        L"return a;})()};"
        L"return JSON.stringify(r);})()";

    g_web->ExecuteScript(
        kProbe,
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [](HRESULT hr, LPCWSTR result) -> HRESULT {
                wchar_t tmp[MAX_PATH]{};
                GetTempPathW(MAX_PATH, tmp);
                const std::wstring path = std::wstring(tmp) +
                    (g_clickId.empty() ? L"fav-spoofer-selftest.txt"
                                       : L"fav-spoofer-click.txt");

                FILE *f = nullptr;
                if (_wfopen_s(&f, path.c_str(), L"w, ccs=UTF-8") == 0 && f) {
                    fwprintf(f, L"hr=0x%08lX\n%s\n",
                             static_cast<unsigned long>(hr),
                             (SUCCEEDED(hr) && result) ? result : L"(no result)");
                    fclose(f);
                }
                PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
                return S_OK;
            }).Get());
}

void ConfigureWebView(ICoreWebView2 *web, const std::wstring &uiDir)
{
    ComPtr<ICoreWebView2Settings> st;
    if (SUCCEEDED(web->get_Settings(&st)) && st) {
        st->put_AreDefaultContextMenusEnabled(FALSE);
        st->put_AreDevToolsEnabled(FALSE);
        st->put_IsStatusBarEnabled(FALSE);
        st->put_IsZoomControlEnabled(FALSE);
        st->put_AreDefaultScriptDialogsEnabled(FALSE);
    }

    // The page is a folder on disk under LOCALAPPDATA, mounted as an https
    // origin so the browser treats it as a normal secure site: real MIME
    // types, working relative links, no file:// restrictions.
    ComPtr<ICoreWebView2_3> web3;
    if (FAILED(web->QueryInterface(IID_PPV_ARGS(&web3))) || !web3) {
        g_failed = true;
        return;
    }
    if (FAILED(web3->SetVirtualHostNameToFolderMapping(
            L"fav.local", uiDir.c_str(),
            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS))) {
        g_failed = true;
        return;
    }

    web->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT {
                LPWSTR json = nullptr;
                if (SUCCEEDED(args->get_WebMessageAsJson(&json)) && json) {
                    const std::wstring copy(json);
                    CoTaskMemFree(json);
                    {
                        std::lock_guard<std::mutex> lock(g_qLock);
                        if (g_cmds.size() < 256)
                            g_cmds.push_back(copy);
                    }
                    PostMessageW(g_hwnd, WM_APP_CMD, 0, 0);
                }
                return S_OK;
            }).Get(),
        &g_tokMessage);

    // Keeps the first load error on window so --selftest can report it
    // instead of failing silently behind a blank panel.
    web->AddScriptToExecuteOnDocumentCreated(
        L"window.__favErr='';"
        L"window.addEventListener('error',function(e){"
        L"window.__favErr+=(e.message||'?')+' @'+(e.filename||'?')+':'+(e.lineno||0)+' || ';});",
        nullptr);

    web->Navigate(L"https://fav.local/index.html");
}

void CreateController(ICoreWebView2Controller *ctrl)
{
    if (!ctrl) {
        g_failed = true;
        return;
    }
    g_ctrl = ctrl;

    ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(ctrl->QueryInterface(IID_PPV_ARGS(&ctrl2))) && ctrl2) {
        const COREWEBVIEW2_COLOR bg{ 255, 0x08, 0x09, 0x0D };
        ctrl2->put_DefaultBackgroundColor(bg);
    }

    ctrl->get_CoreWebView2(&g_web);
    if (!g_web) {
        g_failed = true;
        return;
    }

    ConfigureWebView(g_web.Get(), g_uiDir);
    if (g_failed)
        return;

    ctrl->put_IsVisible(TRUE);
    UpdateBounds();
    g_ready = true;
    MarkTiming(L"webview ready");
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_APP_CMD: {
        if (wp == 1) {
            // --auto synthetic start, no page payload to parse.
            if (!g_busy.exchange(true)) {
                std::thread([] {
                    RunCommand(L"start");
                    g_busy = false;
                }).detach();
            }
            return 0;
        }

        std::deque<std::wstring> batch;
        {
            std::lock_guard<std::mutex> lock(g_qLock);
            batch.swap(g_cmds);
        }
        for (const std::wstring &c : batch)
            DispatchPageMessage(c);
        return 0;
    }

    case WM_APP_LOG:
        FlushLogs();
        return 0;

    case WM_APP_DONE:
        PushState();
        return 0;

    case WM_SIZE:
        UpdateBounds();
        return 0;

    case WM_GETMINMAXINFO: {
        auto *mmi = reinterpret_cast<MINMAXINFO *>(lp);
        if (mmi) {
            mmi->ptMinTrackSize.x = kMinW;
            mmi->ptMinTrackSize.y = kMinH;
        }
        return 0;
    }

    case WM_TIMER:
        if (wp == 1) {
            KillTimer(hwnd, 1);
            RunSelfTest();
        } else if (wp == 2) {
            KillTimer(hwnd, 2);
            SelfTestProbe();
        } else if (wp == 3) {
            KillTimer(hwnd, 3);
            if (g_web && !g_startView.empty()) {
                // The page boots asynchronously; poll for the nav button instead of guessing.
                const std::wstring js =
                    L"(function(){var want='" + g_startView +
                    L"',n=0,t=setInterval(function(){var b=document.querySelector('[data-view=\"'+want+'\"]');"
                    L"if(b){clearInterval(t);b.click();}else if(++n>60){clearInterval(t);}},100);return 'ok';})()";
                g_web->ExecuteScript(js.c_str(), nullptr);
            }
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH b = CreateSolidBrush(RGB(0x08, 0x09, 0x0D));
        FillRect(dc, &rc, b);
        DeleteObject(b);

        // The frame is on screen before the browser is: name it, so the first
        // second reads as "starting" rather than "nothing happened".
        if (!g_ready) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(0x3A, 0x40, 0x55));
            HFONT f = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH, L"Segoe UI");
            HGDIOBJ old = SelectObject(dc, f);
            RECT text = rc;
            text.top = rc.bottom / 2 - 10;
            DrawTextW(dc, L"FAV Spoofer   ·   starting", -1, &text,
                      DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, old);
            DeleteObject(f);
        }

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU)
            return 0;
        break;

    case WM_CLOSE:
        if (g_ctrl)
            g_ctrl->Close();
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int RunWebUi(HINSTANCE inst, PWSTR cmd, int show)
{
    g_t0 = GetTickCount64();
    g_timing = cmd && wcsstr(cmd, L"--timing");
    MarkTiming(L"entry");

    g_autoRun = cmd && wcsstr(cmd, L"--auto");
    g_selfTest = cmd && wcsstr(cmd, L"--selftest");
    if (cmd && wcsstr(cmd, L"--cleaner"))
        g_startView = L"cleaner";
    else if (cmd && wcsstr(cmd, L"--settings"))
        g_startView = L"settings";

    if (cmd && wcsstr(cmd, L"--click=")) {
        const wchar_t *at = wcsstr(cmd, L"--click=") + 8;
        while (*at && *at != L' ')
            g_clickId.push_back(*at++);
    }

    // The engine in actions.cpp reports through two function pointers. The
    // classic window points them at its own paint code; here they point at the
    // page queue, so every line the chain prints lands in the console.
    SetEngineSinks(QueueLog, QueueStatus);

    // Seed the identity before the window exists, exactly like the GDI window
    // does at WM_CREATE. Without this the chain carries an empty profile and
    // writes blanks, and the page shows values it invented for itself.
    {
        wchar_t sys[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"SystemDrive", sys, MAX_PATH) >= 2 && sys[1] == L':')
            g_engine.volumeDrive = static_cast<wchar_t>(towupper(sys[0]));
    }
    MakeProfile(g_engine.profile);
    ActRegenerateFirmware();

    // What is about to be written, before anything is written. One line, the
    // two values people actually ask about.
    QueueLog(std::wstring(L"[OK] identity seeded - MachineGuid ") + g_engine.profile.MachineGuid);
    QueueLog(std::wstring(L"[OK] identity seeded - disk serial ") +
             ActAsciiToWide(g_engine.profile.DiskSerial));

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 1;

    // Everything writable lives under LOCALAPPDATA: the page copy the virtual
    // host serves and the WebView2 profile. A read-only exe still works.
    std::wstring root;
    wchar_t *known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known) {
        root = std::wstring(known) + L"\\FavSpoofer";
        CoTaskMemFree(known);
    } else {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp);
        root = std::wstring(tmp) + L"FavSpoofer";
    }
    CreateDirectoryW(root.c_str(), nullptr);

    g_uiDir = root + L"\\ui";
    if (!ExtractUi(g_uiDir)) {
        CoUninitialize();
        return 1;
    }
    MarkTiming(L"page extracted");

    std::wstring dataDir = root + L"\\WebView2";
    CreateDirectoryW(dataDir.c_str(), nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                             0, 0, LR_DEFAULTSIZE | LR_SHARED));
    wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON),
                                               GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    wc.hbrBackground = CreateSolidBrush(RGB(0x08, 0x09, 0x0D));
    wc.lpszClassName = L"FavSpooferWeb";
    if (!RegisterClassExW(&wc)) {
        CoUninitialize();
        return 1;
    }

    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    int x = (sw - kWinW) / 2;
    int y = (sh - kWinH) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"FAV Spoofer",
                             WS_POPUP | WS_CLIPCHILDREN,
                             x, y, kWinW, kWinH,
                             nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) {
        CoUninitialize();
        return 1;
    }
    MarkTiming(L"window created");
    // Show the frame straight away with the splash, so the click answers
    // immediately instead of nothing happening for a second and a half. If the
    // runtime is missing this frame is torn down and the classic window takes
    // over - the only case where the flash is visible.
    ShowWindow(g_hwnd, show ? show : SW_SHOWNORMAL);
    SetForegroundWindow(g_hwnd);
    UpdateWindow(g_hwnd);
    MarkTiming(L"window shown");

    // Start the browser before the window is painted. Environment creation is
    // the long pole on a cold start, and it overlaps with showing the frame.
    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, dataDir.c_str(), MakeEnvOptions().Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [](HRESULT result, ICoreWebView2Environment *env) -> HRESULT {
                MarkTiming(L"browser engine ready");
                if (FAILED(result) || !env) {
                    g_failed = true;
                    return S_OK;
                }
                g_env = env;
                g_env->CreateCoreWebView2Controller(
                    g_hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [](HRESULT r2, ICoreWebView2Controller *ctrl) -> HRESULT {
                            if (FAILED(r2) || !ctrl)
                                g_failed = true;
                            else
                                CreateController(ctrl);
                            return S_OK;
                        }).Get());
                return S_OK;
            }).Get());

    if (FAILED(hr)) {
        DestroyWindow(g_hwnd);
        g_hwnd = nullptr;
        CoUninitialize();
        return 1;
    }

    // The frame is already on screen by now; this loop only pumps messages so
    // the browser callbacks can land on this thread.
    const ULONGLONG deadline = GetTickCount64() + 15000;
    while (!g_ready && !g_failed && GetTickCount64() < deadline) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(10);
    }

    if (!g_ready) {
        if (g_ctrl)
            g_ctrl->Close();
        g_ctrl.Reset();
        g_web.Reset();
        g_env.Reset();
        DestroyWindow(g_hwnd);
        g_hwnd = nullptr;
        CoUninitialize();
        return 1;
    }
    MarkTiming(L"controller ready");

    UpdateWindow(g_hwnd);

    if (g_selfTest || !g_clickId.empty())
        SetTimer(g_hwnd, 1, 2000, nullptr);

    // Development convenience: open straight on a page for a screenshot run.
    if (!g_startView.empty())
        SetTimer(g_hwnd, 3, 1200, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_web.Reset();
    if (g_ctrl) {
        g_ctrl->Close();
        g_ctrl.Reset();
    }
    g_env.Reset();
    g_hwnd = nullptr;
    CoUninitialize();
    return 0;
}
