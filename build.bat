@echo off
setlocal

set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR="
for /f "usebackq tokens=*" %%i in (`"%VSW%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if "%VSDIR%"=="" (
    echo Visual Studio with the C++ workload was not found.
    exit /b 1
)
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 -no_logo
if errorlevel 1 exit /b 1

echo [0/3] embedding driver into the exe
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0make_blob.ps1"
if errorlevel 1 exit /b 1

echo [1/3] kernel driver
if exist "%~dp0driver\x64\Release\HwidSpoofer.sys" (
    echo using existing HwidSpoofer.sys
) else (
    msbuild "%~dp0driver\HwidSpoofer.vcxproj" /p:Configuration=Release /p:Platform=x64 /v:m /nologo
    if errorlevel 1 exit /b 1
)

if not exist "%~dp0bin" mkdir "%~dp0bin"

echo [2/3] page resources
rc /nologo /fo "%~dp0bin\ui.res" "%~dp0ui.rc"
if errorlevel 1 exit /b 1

echo [3/3] GUI
set "COMMON=usermode\actions.cpp usermode\driver_client.cpp usermode\identity.cpp usermode\volume.cpp usermode\mac.cpp usermode\traces.cpp usermode\journal.cpp usermode\winid.cpp usermode\wmi.cpp usermode\tpm.cpp usermode\sentry.cpp usermode\surfaces.cpp usermode\webui.cpp"
set "FLAGS=/nologo /std:c++20 /EHsc /O2 /GL /W4 /permissive- /Zi /utf-8 /DUNICODE /D_UNICODE /I third_party\webview2\include"
set "LIBS=setupapi.lib advapi32.lib shell32.lib ole32.lib oleaut32.lib shlwapi.lib dwmapi.lib gdiplus.lib third_party\webview2\lib\x64\WebView2LoaderStatic.lib"

cl %FLAGS% usermode\entry.cpp usermode\gui.cpp %COMMON% /Fo:"%~dp0bin\\" /Fd:"%~dp0bin\\" /Fe:"%~dp0bin\RobRunSpoofer.exe" /link /LTCG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS /DEBUG /PDB:"%~dp0bin\RobRunSpoofer.pdb" %LIBS% "%~dp0bin\ui.res"
if errorlevel 1 exit /b 1

copy /y "%~dp0driver\x64\Release\HwidSpoofer.sys" "%~dp0bin\HwidSpoofer.sys" >nul
echo.
echo built: bin\RobRunSpoofer.exe
