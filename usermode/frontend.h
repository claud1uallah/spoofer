#pragma once

#include <windows.h>

// The two front ends. Both drive the same action layer in actions.cpp, so the
// chrome differs and the engine does not.
int RunWebUi(HINSTANCE inst, PWSTR cmd, int show);        // webui.cpp
int RunClassicWindow(HINSTANCE inst, PWSTR cmd, int show); // gui.cpp
