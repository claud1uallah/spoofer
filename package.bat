@echo off
setlocal
cd /d "%~dp0"

call build.bat
if errorlevel 1 exit /b 1

if not exist "bin\RobRunSpoofer.exe" (
    echo RobRunSpoofer.exe was not built
    exit /b 1
)

set "OUT=%~dp0dist\RobRunSpoofer"
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%"

copy /y "bin\RobRunSpoofer.exe"    "%OUT%\" >nul
copy /y "bin\RobRunSpoofer.pdb"    "%OUT%\" >nul
copy /y "bin\HwidSpoofer.sys"      "%OUT%\" >nul
copy /y "bin\HwidSpoofer.pdb"      "%OUT%\" >nul
copy /y "README.txt"               "%OUT%\" >nul
copy /y "README-ANALYZER.txt"      "%OUT%\" >nul

rem Machine artifacts must never travel with a release: the saved game path
rem is this machine's Steam library and the seed/journal files belong to the
rem install that produced them.
del /q "%OUT%\rob_run_path.txt" 2>nul
del /q "%OUT%\*.seed"           2>nul
del /q "%OUT%\*.dat"            2>nul

if exist "%~dp0dist\RobRunSpoofer.zip" del /q "%~dp0dist\RobRunSpoofer.zip"
powershell -NoProfile -Command "Compress-Archive -Path '%OUT%\*' -DestinationPath '%~dp0dist\RobRunSpoofer.zip' -Force"

echo.
echo ready for upload: dist\RobRunSpoofer.zip
dir /b "%OUT%"
