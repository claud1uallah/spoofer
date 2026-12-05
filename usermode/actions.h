#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include <cstdint>
#include "../include/spoofer.h"

// The action layer. Everything that touches the machine lives here, so both
// front ends (the WebView2 page and the classic GDI window) drive one copy of
// the logic instead of two drifting ones.

enum Vector { V_DISK = 0, V_UNLINK, V_GUID, V_SMBIOS, V_MAC, V_VOLUME, V_TPM, V_COUNT };
enum Extra  { X_CLEAN = 0, X_FIND, X_COUNT };

struct EngineState {
    bool toggles[V_COUNT] = { true, true, true, true, true, true, true };
    bool extra[X_COUNT]   = { true, true };
    SPOOF_PROFILE profile{};
    std::vector<bool> traceOn;
    wchar_t volumeDrive = L'C';
    bool autoStart = false;
    std::wstring fwUuid;
    std::wstring fwCpu;
};

extern EngineState g_engine;

// Sinks are installed once by whichever front end is running. Null sinks are
// legal - the action still runs, the output just goes nowhere.
void SetEngineSinks(void (*log)(const std::wstring &), void (*status)(const std::wstring &));
void EngLog(const std::wstring &line);
void EngStatus(const std::wstring &s);

std::wstring ActAsciiToWide(const char *s);
std::wstring ActMacText(const SPOOF_PROFILE &p);
const wchar_t *ActVectorLabel(int v);
std::wstring ActVectorValue(int v);

void ActDefaults();
void ActRegenerate();
void ActRegenerateFirmware();
// Returns false when this process stepped aside (elevated relaunch), so the
// caller knows not to report success.
bool ActStart();
void ActClean(bool dryRun);
void ActRestoreReg();
void ActRestoreAll();
void ActResetOptions();
void ActDiagnose();

std::vector<uint32_t> ActSelectedTraces();
