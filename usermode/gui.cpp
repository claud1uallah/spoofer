#include "usermode.h"
#include "actions.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "gdiplus.lib")

using namespace Gdiplus;

namespace {

constexpr int kWidth  = 780;
constexpr int kHeight = 640;
constexpr int kSide   = 164;

constexpr COLORREF kBg      = RGB(0x0D, 0x0E, 0x13);
constexpr COLORREF kSideBg  = RGB(0x09, 0x0A, 0x0E);
constexpr COLORREF kPanel   = RGB(0x13, 0x15, 0x1D);
constexpr COLORREF kText    = RGB(0xE8, 0xEA, 0xF2);
constexpr COLORREF kDim     = RGB(0x7D, 0x84, 0x96);
constexpr COLORREF kAccent  = RGB(0x6C, 0x63, 0xFF);
constexpr COLORREF kAccSoft = RGB(0x8C, 0x83, 0xFF);
constexpr COLORREF kOff     = RGB(0x2B, 0x2E, 0x3B);
constexpr COLORREF kBorder  = RGB(0x23, 0x27, 0x35);
constexpr COLORREF kLogo    = RGB(0xD6, 0xDE, 0xFF);
constexpr COLORREF kErr     = RGB(0xFF, 0x5C, 0x7A);
constexpr COLORREF kOk      = RGB(0x3D, 0xDC, 0x97);

struct UiState {
    std::vector<RECT> toggleRects;
    std::vector<RECT> extraRects;
    std::vector<RECT> buttonRects;
    std::vector<RECT> navRects;
    std::vector<RECT> settingRects;
    std::vector<RECT> traceRects;
    std::vector<RECT> cleanerRects;
    RECT closeRect{};
    RECT consoleClearRect{};
    RECT consoleRect{};
    RECT scrollUpRect{};
    RECT scrollDownRect{};
    RECT scrollTrackRect{};
    RECT scrollThumbRect{};
    int  consoleScroll = 0;
    int  maxConsoleLines = 1;
    bool draggingThumb = false;
    int  hover = -1;
    int  view  = 0;
    std::wstring status = L"ready. press Start Spoofer when the values look right.";
    std::vector<std::wstring> console;
};

UiState g_ui;

HFONT g_fTitle = nullptr;
HFONT g_fLabel = nullptr;
HFONT g_fSmall = nullptr;
HFONT g_fBtn   = nullptr;
HFONT g_fMono  = nullptr;
ULONG_PTR g_gdiplusToken = 0;

// Sinks the action layer writes through. The classic window keeps its own
// scrollback here; the web front end installs its own pair.
void SetStatus(const std::wstring &s) { g_ui.status = s; }


void CopyText(const std::wstring &s)
{
    if (!OpenClipboard(nullptr))
        return;
    EmptyClipboard();

    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (mem) {
        wchar_t *dst = static_cast<wchar_t *>(GlobalLock(mem));
        if (dst) {
            memcpy(dst, s.c_str(), (s.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

void LogConsole(const std::wstring &line)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[32];
    swprintf_s(stamp, L"[%02u:%02u:%02u] ", t.wHour, t.wMinute, t.wSecond);
    g_ui.console.push_back(std::wstring(stamp) + line);
    if (g_ui.console.size() > 200)
        g_ui.console.erase(g_ui.console.begin());
}

void ClampConsoleScroll()
{
    int count = static_cast<int>(g_ui.console.size());
    int maxScroll = count > g_ui.maxConsoleLines ? count - g_ui.maxConsoleLines : 0;
    if (g_ui.consoleScroll > maxScroll) g_ui.consoleScroll = maxScroll;
    if (g_ui.consoleScroll < 0) g_ui.consoleScroll = 0;
}

void FillRectC(HDC dc, RECT r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

void RoundFill(HDC dc, RECT r, int rad, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

void Border(HDC dc, RECT r, COLORREF c)
{
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ old = SelectObject(dc, p);
    HGDIOBJ br = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, old); SelectObject(dc, br);
    DeleteObject(p);
}

void Text(HDC dc, const std::wstring &s, RECT r, COLORREF c, HFONT f, UINT fmt)
{
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &r, fmt);
    SelectObject(dc, old);
}

// Stroke-only mark, drawn from the same outline that was supplied:
// a four-point sparkle whose right tip becomes the top bar, plus the F.
void DrawLogo(Graphics &g, int x, int y, int size)
{
    REAL s = static_cast<REAL>(size) / 100.0f;
    g.TranslateTransform(static_cast<REAL>(x), static_cast<REAL>(y));
    g.ScaleTransform(s, s);

    Pen pen(Gdiplus::Color(255, 0xD6, 0xDE, 0xFF), 1.4f / s);
    pen.SetLineJoin(LineJoinRound);
    pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);

    PointF sparkle[] = {
        {  0, 29 }, { 13, 13 }, { 26,  0 }, { 48, 18 },
        {100, 20 }, {100, 38 }, { 48, 41 }, { 26, 55 }, { 13, 45 }
    };
    GraphicsPath mark;
    mark.AddPolygon(sparkle, 9);
    mark.CloseFigure();

    PointF stem[] = { {35, 57}, {45, 57}, {45, 100}, {35, 100} };
    PointF arm[]  = { {44, 57}, {82, 57}, {82, 68},  {44, 68}  };
    GraphicsPath letter;
    letter.AddPolygon(stem, 4);
    letter.AddPolygon(arm, 4);

    g.DrawPath(&pen, &mark);
    g.DrawPath(&pen, &letter);
    g.ResetTransform();
}

void DrawNavIcon(HDC dc, int id, int x, int y)
{
    if (id == 0) {
        POINT house[] = { {x+7,y+2},{x+13,y+7},{x+12,y+14},{x+2,y+14},{x+1,y+7} };
        HBRUSH b = CreateSolidBrush(kDim);
        HPEN p = CreatePen(PS_SOLID, 1, kDim);
        HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
        Polygon(dc, house, 5);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(b); DeleteObject(p);
    } else if (id == 1) {
        RECT r{ x+2, y+3, x+12, y+13 };
        HPEN p = CreatePen(PS_SOLID, 2, kDim);
        HGDIOBJ old = SelectObject(dc, p);
        HGDIOBJ br = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, r.left, r.top, r.right, r.bottom);
        Rectangle(dc, x+6, y, x+8, y+4);
        Rectangle(dc, x+6, y+12, x+8, y+16);
        SelectObject(dc, old); SelectObject(dc, br);
        DeleteObject(p);
    } else {
        RECT r{ x+1, y+2, x+13, y+14 };
        HPEN p = CreatePen(PS_SOLID, 2, kDim);
        HGDIOBJ old = SelectObject(dc, p);
        HGDIOBJ br = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, r.left, r.top, r.right, r.bottom);
        FillRectC(dc, RECT{ x+6, y+5, x+8, y+7 }, kDim);
        FillRectC(dc, RECT{ x+6, y+9, x+8, y+12 }, kDim);
        SelectObject(dc, old); SelectObject(dc, br);
        DeleteObject(p);
    }
}

void DrawToggle(HDC dc, RECT r, bool on, bool hot)
{
    COLORREF track = on ? kAccent : (hot ? RGB(0x3A, 0x3E, 0x50) : kOff);
    RoundFill(dc, r, (r.bottom - r.top) / 2 + 2, track);
    int d = (r.bottom - r.top) - 6;
    int x = on ? (r.right - 3 - d) : (r.left + 3);
    RECT knob{ x, r.top + 3, x + d, r.bottom - 3 };
    RoundFill(dc, knob, d, on ? RGB(0xFF, 0xFF, 0xFF) : RGB(0x8A, 0x90, 0xA2));
}

void DrawStarfield(HDC dc)
{
    unsigned seed = 0x51F0A3u;
    for (int i = 0; i < 70; i++) {
        seed = seed * 1664525u + 1013904223u;
        int x = kSide + 20 + static_cast<int>((seed >> 8) % (kWidth - kSide - 34));
        seed = seed * 1664525u + 1013904223u;
        int y = 20 + static_cast<int>((seed >> 8) % (kHeight - 40));
        FillRectC(dc, RECT{ x, y, x + 1, y + 1 }, RGB(0x2A, 0x2E, 0x3C));
    }
}

void DrawProductsPane(HDC dc)
{
    RECT optLabel{ 188, 74, 470, 94 };
    Text(dc, L"OPTIONS", optLabel, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT addLabel{ 540, 74, kWidth - 30, 94 };
    Text(dc, L"ADDITIONAL", addLabel, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);

    FillRectC(dc, RECT{ 188, 96, 478, 97 }, kBorder);
    FillRectC(dc, RECT{ 540, 96, kWidth - 26, 97 }, kBorder);

    g_ui.toggleRects.assign(V_COUNT, RECT{});
    for (int i = 0; i < V_COUNT; i++) {
        int y = 108 + i * 38;
        RECT tr{ 188, y + 8, 226, y + 28 };
        DrawToggle(dc, tr, g_engine.toggles[i], g_ui.hover == i);

        RECT lab{ 238, y, 478, y + 20 };
        Text(dc, ActVectorLabel(i), lab, kText, g_fLabel, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        RECT val{ 238, y + 20, 478, y + 38 };
        Text(dc, ActVectorValue(i), val, kDim, g_fSmall,
             DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

        g_ui.toggleRects[i] = RECT{ 184, y, 478, y + 36 };
    }

    g_ui.extraRects.assign(X_COUNT, RECT{});
    const wchar_t *extraLabels[X_COUNT] = { L"Clean traces on Load", L"Auto find game" };
    for (int i = 0; i < X_COUNT; i++) {
        int y = 108 + i * 42;
        RECT tr{ 540, y + 8, 578, y + 28 };
        DrawToggle(dc, tr, g_engine.extra[i], g_ui.hover == V_COUNT + i);
        RECT lab{ 590, y, kWidth - 26, y + 38 };
        Text(dc, extraLabels[i], lab, kText, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        g_ui.extraRects[i] = RECT{ 536, y, kWidth - 26, y + 38 };
    }

    g_ui.buttonRects.assign(2, RECT{});

    // One button, whole chain. Elevation, Defender exclusion, every enabled
    // vector, the driver attempt and the trace pass all hang off this.
    RECT load{ 188, 344, 720, 390 };
    RoundFill(dc, load, 10, g_ui.hover == 100 ? RGB(0x22, 0x26, 0x38) : kPanel);
    Border(dc, load, g_ui.hover == 100 ? kAccSoft : kBorder);
    Text(dc, L"Start Spoofer", load, kAccSoft, g_fLabel, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.buttonRects[0] = load;

    RECT reset{ 540, 202, 720, 238 };
    RoundFill(dc, reset, 8, g_ui.hover == 101 ? RGB(0x1D, 0x20, 0x2E) : kPanel);
    Border(dc, reset, kBorder);
    Text(dc, L"Reset options", reset, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.buttonRects[1] = reset;
}

// Cleaner page: every trace target in one table, two columns, toggle per row.
// The list comes from TraceTargets() so the UI and the engine cannot drift.
void DrawCleanerPane(HDC dc)
{
    const std::vector<TraceTarget> &targets = TraceTargets();
    if (g_engine.traceOn.size() != targets.size())
        g_engine.traceOn.assign(targets.size(), true);

    RECT head{ 188, 74, 430, 94 };
    Text(dc, L"TRACE TARGETS", head, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    FillRectC(dc, RECT{ 188, 96, 720, 97 }, kBorder);

    g_ui.cleanerRects.assign(3, RECT{});
    // Clean selected lives on the console header bar, next to the log it acts on.
    // The other two stay in the page header.
    const wchar_t *btns[3] = { L"Preview", L"", L"Restore reg" };
    int bx[3]  = { 508, 0, 604 };
    int bw[3]  = { 88, 0, 88 };
    for (int i = 0; i < 3; i++) {
        if (btns[i][0] == 0)
            continue;
        RECT r{ bx[i], 68, bx[i] + bw[i], 94 };
        RoundFill(dc, r, 8, g_ui.hover == 500 + i ? RGB(0x1D, 0x20, 0x2E) : kPanel);
        Border(dc, r, kBorder);
        Text(dc, btns[i], r, kAccSoft, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        g_ui.cleanerRects[i] = r;
    }

    g_ui.traceRects.assign(targets.size(), RECT{});
    const int rowH = 20;
    const int perCol = 12;

    for (size_t i = 0; i < targets.size(); i++) {
        int col = static_cast<int>(i) / perCol;
        int row = static_cast<int>(i) % perCol;
        int x = col == 0 ? 188 : 462;
        int y = 104 + row * rowH;

        RECT tr{ x, y + 3, x + 30, y + 19 };
        DrawToggle(dc, tr, g_engine.traceOn[i], g_ui.hover == 600 + static_cast<int>(i));

        RECT lab{ x + 38, y, x + 244, y + rowH };
        Text(dc, targets[i].label, lab, kText, g_fSmall,
             DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

        g_ui.traceRects[i] = RECT{ x, y, x + 248, y + rowH };
    }

    // Centred above the console, on its own row under the target table.
    RECT clean{ 324, 348, 584, 390 };
    RoundFill(dc, clean, 9, g_ui.hover == 501 ? RGB(0x22, 0x26, 0x38) : kPanel);
    Border(dc, clean, g_ui.hover == 501 ? kAccSoft : kBorder);
    Text(dc, L"Start Clean Selected", clean, kAccSoft, g_fLabel,
         DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.cleanerRects[1] = clean;
}

void DrawSettingsPane(HDC dc)
{
    RECT label{ 188, 74, 455, 94 };
    Text(dc, L"SETTINGS", label, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT fwLabel{ 474, 74, 720, 94 };
    Text(dc, L"FIRMWARE IDS", fwLabel, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    FillRectC(dc, RECT{ 188, 96, 720, 97 }, kBorder);
    FillRectC(dc, RECT{ 470, 105, 471, 400 }, kBorder);

    g_ui.settingRects.assign(8, RECT{});

    // Boot volume
    RECT volLab{ 188, 112, 360, 144 };
    Text(dc, L"Boot volume", volLab, kText, g_fLabel, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT volVal{ 188, 138, 360, 156 };
    Text(dc, L"click to change the drive letter", volVal, kDim, g_fSmall,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT volBtn{ 380, 118, 450, 152 };
    RoundFill(dc, volBtn, 8, kPanel); Border(dc, volBtn, kBorder);
    std::wstring drive(1, g_engine.volumeDrive);
    Text(dc, drive, volBtn, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.settingRects[0] = volBtn;

    // Auto start
    RECT autoLab{ 188, 164, 360, 196 };
    Text(dc, L"Start driver with Windows", autoLab, kText, g_fLabel, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT autoVal{ 188, 190, 360, 208 };
    Text(dc, L"SERVICE_AUTO_START", autoVal, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT autoTr{ 380, 176, 418, 196 };
    DrawToggle(dc, autoTr, g_engine.autoStart, g_ui.hover == 401);
    g_ui.settingRects[1] = RECT{ 376, 164, 452, 204 };

    // Saved game path
    RECT pathLab{ 188, 216, 360, 244 };
    Text(dc, L"Saved game path", pathLab, kText, g_fLabel, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    std::wstring saved = LoadGamePath();
    RECT pathVal{ 188, 240, 358, 258 };
    Text(dc, saved.empty() ? L"not set" : saved, pathVal, kDim, g_fSmall,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    RECT choose{ 360, 222, 405, 254 };
    RoundFill(dc, choose, 8, kPanel); Border(dc, choose, kBorder);
    Text(dc, L"Set", choose, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.settingRects[2] = choose;
    RECT clear{ 410, 222, 455, 254 };
    RoundFill(dc, clear, 8, kPanel); Border(dc, clear, kBorder);
    Text(dc, L"Clear", clear, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.settingRects[3] = clear;

    // Firmware IDs - values to paste into DMIEDIT
    RECT uuidLab{ 484, 110, 660, 132 };
    Text(dc, L"System UUID  /  SMBIOS Type 001", uuidLab, kText, g_fSmall,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT uuidVal{ 484, 136, 656, 162 };
    RoundFill(dc, uuidVal, 6, RGB(0x10, 0x12, 0x17));
    Text(dc, g_engine.fwUuid, uuidVal, kAccSoft, g_fMono,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    RECT copyUuid{ 662, 134, 716, 164 };
    RoundFill(dc, copyUuid, 8, kPanel); Border(dc, copyUuid, kBorder);
    Text(dc, L"Copy", copyUuid, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.settingRects[4] = copyUuid;

    RECT cpuLab{ 484, 176, 660, 198 };
    Text(dc, L"CPU serial  /  SMBIOS Type 004", cpuLab, kText, g_fSmall,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    RECT cpuVal{ 484, 202, 656, 228 };
    RoundFill(dc, cpuVal, 6, RGB(0x10, 0x12, 0x17));
    Text(dc, g_engine.fwCpu, cpuVal, kAccSoft, g_fMono,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    RECT copyCpu{ 662, 200, 716, 230 };
    RoundFill(dc, copyCpu, 8, kPanel); Border(dc, copyCpu, kBorder);
    Text(dc, L"Copy", copyCpu, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.settingRects[5] = copyCpu;

    RECT hint{ 484, 238, 716, 272 };
    Text(dc, L"Paste into DMIEDIT, then apply with the lightning bolt.", hint,
         kDim, g_fSmall, DT_LEFT | DT_WORDBREAK);

    RECT regen{ 484, 288, 716, 324 };
    RoundFill(dc, regen, 8, kPanel); Border(dc, regen, kBorder);
    Text(dc, L"Regenerate Firmware IDs", regen, kAccSoft, g_fBtn,
         DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.settingRects[6] = regen;

    RECT diag{ 484, 340, 716, 378 };
    RoundFill(dc, diag, 8, kPanel); Border(dc, diag, kBorder);
    Text(dc, L"Diagnose", diag, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.settingRects[7] = diag;

    RECT defaults{ 188, 340, 380, 378 };
    RoundFill(dc, defaults, 8, kPanel); Border(dc, defaults, kBorder);
    Text(dc, L"Restore Defaults", defaults, kAccSoft, g_fBtn, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.buttonRects.assign(1, defaults);
}

void Paint(HDC dc)
{
    FillRectC(dc, RECT{ 0, 0, kWidth, kHeight }, kBg);
    FillRectC(dc, RECT{ 0, 0, kSide, kHeight }, kSideBg);
    FillRectC(dc, RECT{ kSide, 0, kSide + 1, kHeight }, kBorder);
    DrawStarfield(dc);

    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeHighQuality);
    DrawLogo(gfx, 26, 26, 52);
    gfx.Flush();

    FillRectC(dc, RECT{ 20, 108, kSide - 20, 109 }, kBorder);

    const wchar_t *navLabels[] = { L"Products", L"Cleaner", L"Settings" };
    g_ui.navRects.assign(3, RECT{});

    for (int i = 0; i < 3; i++) {
        RECT r{ 12, 134 + i * 48, kSide - 12, 170 + i * 48 };
        bool active = (g_ui.view == i);
        bool hot = (g_ui.hover == 200 + i);
        RoundFill(dc, r, 8, active ? RGB(0x19, 0x1B, 0x33) : (hot ? RGB(0x16, 0x18, 0x24) : kSideBg));
        if (active)
            FillRectC(dc, RECT{ r.left, r.top + 6, r.left + 2, r.bottom - 6 }, kAccent);

        DrawNavIcon(dc, i, r.left + 12, r.top + 10);
        RECT t{ r.left + 34, r.top, r.right - 8, r.bottom };
        Text(dc, navLabels[i], t, active ? kText : kDim, g_fSmall,
             DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        g_ui.navRects[i] = r;
    }

    RECT title{ 188, 24, kWidth - 40, 58 };
    Text(dc, L"FAV Spoofer", title, kText, g_fTitle, DT_SINGLELINE | DT_VCENTER | DT_LEFT);

    g_ui.closeRect = RECT{ kWidth - 36, 20, kWidth - 18, 38 };
    RECT ct = g_ui.closeRect;
    Text(dc, L"x", ct, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

    if (g_ui.view == 0)
        DrawProductsPane(dc);
    else if (g_ui.view == 1)
        DrawCleanerPane(dc);
    else
        DrawSettingsPane(dc);

    RECT consolePanel{ 188, 392, 720, 604 };
    RoundFill(dc, consolePanel, 10, RGB(0x11, 0x13, 0x1A));
    Border(dc, consolePanel, kBorder);

    RECT cLabel{ consolePanel.left + 16, consolePanel.top + 9,
                 consolePanel.right - 90, consolePanel.top + 31 };
    Text(dc, L"CONSOLE", cLabel, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_LEFT);

    RECT clearBtn{ consolePanel.right - 76, consolePanel.top + 7,
                   consolePanel.right - 14, consolePanel.top + 31 };
    RoundFill(dc, clearBtn, 7, kPanel); Border(dc, clearBtn, kBorder);
    Text(dc, L"Clear", clearBtn, kAccSoft, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    g_ui.consoleClearRect = clearBtn;

    g_ui.consoleRect = consolePanel;

    RECT body{ consolePanel.left + 16, consolePanel.top + 40,
               consolePanel.right - 24, consolePanel.bottom - 12 };
    int lineH = 18;
    int maxLines = (body.bottom - body.top) / lineH;
    if (maxLines < 1)
        maxLines = 1;
    g_ui.maxConsoleLines = maxLines;

    int count = static_cast<int>(g_ui.console.size());
    int maxScroll = count > maxLines ? count - maxLines : 0;
    if (g_ui.consoleScroll > maxScroll) g_ui.consoleScroll = maxScroll;
    if (g_ui.consoleScroll < 0) g_ui.consoleScroll = 0;

    int end = count - g_ui.consoleScroll;
    int start = end > maxLines ? end - maxLines : 0;
    int y = body.top;

    for (int i = start; i < end; i++) {
        const std::wstring &l = g_ui.console[i];
        COLORREF c = kDim;
        if (l.find(L"[OK]") != std::wstring::npos || l.find(L"done") != std::wstring::npos)
            c = kOk;
        else if (l.find(L"error") != std::wstring::npos || l.find(L"failed") != std::wstring::npos)
            c = kErr;
        RECT lr{ body.left, y, body.right, y + lineH };
        Text(dc, l, lr, c, g_fMono, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
        y += lineH;
    }
    if (count == 0) {
        RECT lr{ body.left, body.top, body.right, body.top + lineH };
        Text(dc, L"waiting for order.", lr, kDim, g_fMono, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    }

    RECT track{ consolePanel.right - 18, consolePanel.top + 43,
                consolePanel.right - 8, consolePanel.bottom - 15 };
    g_ui.scrollTrackRect = track;
    RoundFill(dc, track, 4, RGB(0x0A, 0x0B, 0x0F));

    g_ui.scrollUpRect = RECT{ track.left, track.top, track.right, track.top + 15 };
    g_ui.scrollDownRect = RECT{ track.left, track.bottom - 15, track.right, track.bottom };
    Text(dc, L"^", g_ui.scrollUpRect, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    Text(dc, L"v", g_ui.scrollDownRect, kDim, g_fSmall, DT_SINGLELINE | DT_VCENTER | DT_CENTER);

    RECT bar{ track.left, track.top + 17, track.right, track.bottom - 17 };
    int barH = bar.bottom - bar.top;
    int thumbH = (count > 0 && barH > 0) ? (barH * maxLines / count) : barH;
    if (thumbH < 18) thumbH = 18;
    if (thumbH > barH) thumbH = barH;
    int span = barH - thumbH;
    // The newest lines live at the bottom, so scroll 0 puts the thumb at the bottom.
    int pos = (maxScroll > 0)
                  ? static_cast<int>((long long)span * (maxScroll - g_ui.consoleScroll) / maxScroll)
                  : 0;
    g_ui.scrollThumbRect = RECT{ bar.left, bar.top + pos, bar.right, bar.top + pos + thumbH };
    RoundFill(dc, g_ui.scrollThumbRect, 4,
              g_ui.hover == 312 ? kAccSoft : kAccent);

    RECT status{ 188, 610, kWidth - 26, 632 };
    RoundFill(dc, status, 6, RGB(0x11, 0x13, 0x1A));
    COLORREF sc = (g_ui.status.rfind(L"error", 0) == 0 ||
                   g_ui.status.rfind(L"failed", 0) == 0) ? kErr : kDim;
    Text(dc, g_ui.status, status, sc, g_fSmall,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
}

bool PickFolder(std::wstring &out)
{
    IFileOpenDialog *dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dlg))))
        return false;

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"Select the Rob Run folder");

    bool ok = false;
    if (SUCCEEDED(dlg->Show(nullptr))) {
        IShellItem *item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                out = path;
                CoTaskMemFree(path);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

int HitTest(POINT pt)
{
    if (PtInRect(&g_ui.closeRect, pt)) return 300;
    if (PtInRect(&g_ui.consoleClearRect, pt)) return 301;
    if (PtInRect(&g_ui.scrollUpRect, pt)) return 310;
    if (PtInRect(&g_ui.scrollDownRect, pt)) return 311;
    if (PtInRect(&g_ui.scrollThumbRect, pt)) return 312;

    if (g_ui.view == 2) {
        for (size_t i = 0; i < g_ui.settingRects.size(); i++) {
            if (PtInRect(&g_ui.settingRects[i], pt)) return 400 + static_cast<int>(i);
        }
        if (g_ui.buttonRects.size() && PtInRect(&g_ui.buttonRects[0], pt)) return 100;
    } else if (g_ui.view == 1) {
        for (size_t i = 0; i < g_ui.cleanerRects.size(); i++) {
            if (PtInRect(&g_ui.cleanerRects[i], pt)) return 500 + static_cast<int>(i);
        }
        for (size_t i = 0; i < g_ui.traceRects.size(); i++) {
            if (PtInRect(&g_ui.traceRects[i], pt)) return 600 + static_cast<int>(i);
        }
    } else {
        for (size_t i = 0; i < g_ui.toggleRects.size(); i++) {
            if (PtInRect(&g_ui.toggleRects[i], pt)) return static_cast<int>(i);
        }
        for (size_t i = 0; i < g_ui.extraRects.size(); i++) {
            if (PtInRect(&g_ui.extraRects[i], pt)) return V_COUNT + static_cast<int>(i);
        }
        for (size_t i = 0; i < g_ui.buttonRects.size(); i++) {
            if (PtInRect(&g_ui.buttonRects[i], pt)) return 100 + static_cast<int>(i);
        }
    }

    for (size_t i = 0; i < g_ui.navRects.size(); i++) {
        if (PtInRect(&g_ui.navRects[i], pt)) return 200 + static_cast<int>(i);
    }
    return -1;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {

    case WM_CREATE: {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));

        wchar_t envBuf[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"SystemDrive", envBuf, MAX_PATH) >= 2 && envBuf[1] == L':')
            g_engine.volumeDrive = envBuf[0];

        MakeProfile(g_engine.profile);
        ActRegenerateFirmware();
        LogConsole(L"FAV Spoofer ready - elevated session");
        LogConsole(L"[OK] test signing is never touched by this build");

        HANDLE dev = INVALID_HANDLE_VALUE;
        DWORD err = 0;
        if (OpenSpoofer(dev, err)) {
            SPOOF_PROFILE cur{};
            if (QueryProfile(dev, cur) && cur.Active)
                SetStatus(L"driver online - profile already applied");
            else
                SetStatus(L"driver online - press Load to apply");
            CloseHandle(dev);
        } else {
            SetStatus(L"driver offline - press Fix Errors");
            LogConsole(L"driver offline - press Fix Errors or Start Spoofer");
        }

        if (g_engine.extra[X_FIND]) {
            std::wstring game = FindRobRunInstall();
            if (!game.empty()) {
                SaveGamePath(game);
                LogConsole(L"Rob Run located: " + game);
            } else {
                LogConsole(L"Rob Run not found - pick the folder in Settings");
            }
        }
        return 0;
    }

    case WM_NCHITTEST: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        return HitTest(pt) >= 0 ? HTCLIENT : HTCAPTION;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, kWidth, kHeight);
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(mem);
        BitBlt(dc, 0, 0, kWidth, kHeight, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };

        if (g_ui.draggingThumb && (wp & MK_LBUTTON)) {
            int barTop = g_ui.scrollTrackRect.top + 17;
            int barBottom = g_ui.scrollTrackRect.bottom - 17;
            int barH = barBottom - barTop;
            int thumbH = g_ui.scrollThumbRect.bottom - g_ui.scrollThumbRect.top;
            int span = barH - thumbH;
            int count = static_cast<int>(g_ui.console.size());
            int maxScroll = count > g_ui.maxConsoleLines ? count - g_ui.maxConsoleLines : 0;

            if (span > 0 && maxScroll > 0) {
                int rel = pt.y - barTop - thumbH / 2;
                if (rel < 0) rel = 0;
                if (rel > span) rel = span;
                // Thumb at the top shows the earliest lines, so invert it.
                g_ui.consoleScroll = (span - rel) * maxScroll / span;
                ClampConsoleScroll();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }

        int h = HitTest(pt);
        if (h != g_ui.hover) {
            g_ui.hover = h;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSEWHEEL: {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        if (PtInRect(&g_ui.consoleRect, pt)) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            // Wheel up (positive delta) moves toward the earlier lines.
            g_ui.consoleScroll += (delta > 0) ? 3 : -3;
            ClampConsoleScroll();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;
    }

    case WM_LBUTTONUP:
        if (g_ui.draggingThumb) {
            ReleaseCapture();
            g_ui.draggingThumb = false;
        }
        return 0;

    case WM_SETCURSOR: {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        SetCursor(LoadCursorW(nullptr, HitTest(pt) >= 0 ? IDC_HAND : IDC_ARROW));
        return TRUE;
    }

    case WM_LBUTTONDOWN: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int h = HitTest(pt);

        if (h == 310) {
            g_ui.consoleScroll++;
            ClampConsoleScroll();
        } else if (h == 311) {
            g_ui.consoleScroll--;
            ClampConsoleScroll();
        } else if (h == 312) {
            g_ui.draggingThumb = true;
            SetCapture(hwnd);
        } else if (h >= 0 && h < V_COUNT && g_ui.view == 0) {
            g_engine.toggles[h] = !g_engine.toggles[h];
        } else if (h >= static_cast<int>(V_COUNT) && h < static_cast<int>(V_COUNT) + static_cast<int>(X_COUNT) && g_ui.view == 0) {
            g_engine.extra[h - V_COUNT] = !g_engine.extra[h - V_COUNT];
        } else if (h >= 400 && h < 408) {
            switch (h - 400) {
            case 0:
                g_engine.volumeDrive = (g_engine.volumeDrive >= L'Z') ? L'A'
                                                              : (wchar_t)(g_engine.volumeDrive + 1);
                SetStatus(std::wstring(L"boot volume: ") + g_engine.volumeDrive + L":");
                break;
            case 1:
                g_engine.autoStart = !g_engine.autoStart;
                SetStatus(SetDriverAutoStart(g_engine.autoStart)
                              ? L"service start type updated"
                              : L"error - could not change service start type");
                break;
            case 2: {
                std::wstring dir;
                if (PickFolder(dir)) {
                    SaveGamePath(dir);
                    SetStatus(L"game path saved");
                }
                break;
            }
            case 3:
                SaveGamePath(L"");
                SetStatus(L"saved game path cleared");
                break;
            case 4:
                CopyText(g_engine.fwUuid);
                SetStatus(L"System UUID copied");
                break;
            case 5:
                CopyText(g_engine.fwCpu);
                SetStatus(L"CPU serial copied");
                break;
            case 6:
                ActRegenerateFirmware();
                SetStatus(L"firmware IDs regenerated");
                break;
            case 7:
                ActDiagnose();
                break;
            default: break;
            }
        } else if (h == 100) {
            if (g_ui.view == 0) {
                if (!ActStart())
                    PostQuitMessage(0);
            } else {
                ActDefaults();
            }
        } else if (h == 101 && g_ui.view == 0) {
            ActResetOptions();
        } else if (h >= 500 && h <= 502 && g_ui.view == 1) {
            if (h == 500) ActClean(true);
            else if (h == 501) ActClean(false);
            else ActRestoreReg();
        } else if (h >= 600 && g_ui.view == 1) {
            size_t i = static_cast<size_t>(h - 600);
            if (i < g_engine.traceOn.size())
                g_engine.traceOn[i] = !g_engine.traceOn[i];
        } else if (h == 301) {
            g_ui.console.clear();
            g_ui.consoleScroll = 0;
        } else if (h >= 200 && h < 203) {
            g_ui.view = h - 200;
            g_ui.hover = -1;
        } else if (h == 300) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        } else {
            return 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int RunClassicWindow(HINSTANCE inst, PWSTR cmd, int show)
{
    SetEngineSinks(LogConsole, SetStatus);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    GdiplusStartupInput gdiInput;
    GdiplusStartup(&g_gdiplusToken, &gdiInput, nullptr);

    g_fTitle = CreateFontW(-24, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_fLabel = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_fSmall = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_fBtn   = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_fMono  = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           FIXED_PITCH | FF_MODERN, L"Consolas");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"FavSpooferWnd";

    if (!RegisterClassExW(&wc))
        return 1;

    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = CreateWindowExW(WS_EX_LAYERED, wc.lpszClassName, L"FAV Spoofer",
                                WS_POPUP | WS_VISIBLE,
                                (screenW - kWidth) / 2, (screenH - kHeight) / 2,
                                kWidth, kHeight, nullptr, nullptr, inst, nullptr);
    if (!hwnd)
        return 1;

    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    if (cmd && wcsstr(cmd, L"--auto")) {
        ActStart();
        PostQuitMessage(0);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(g_gdiplusToken);
    return 0;
}
