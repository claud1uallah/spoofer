// Entry point. The page front end is the default; the GDI window stays as the
// fallback for a machine without the WebView2 runtime, and for "--classic".
#include "frontend.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    UNREFERENCED_PARAMETER(prev);

    const bool classic = cmd && wcsstr(cmd, L"--classic");
    if (!classic && RunWebUi(inst, cmd, show) == 0)
        return 0;

    return RunClassicWindow(inst, cmd, show);
}
