@echo off
rem Builds build\BDDpi.exe and the installer dist\BD-DPI-Setup.exe (MSVC Build Tools, x64).
rem The installer also carries the official signed Raw Accel game driver files (third_party\rawaccel).
rem Finds Visual Studio / Build Tools with vswhere, so it also runs on GitHub's build machines.
setlocal
cd /d "%~dp0"
where cl >nul 2>nul && goto :ready
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :fallback
for /f "usebackq tokens=*" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto :fallback
if exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
:fallback
where cl >nul 2>nul || call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
where cl >nul 2>nul || (echo Visual Studio C++ Build Tools not found. & exit /b 1)
:ready
if not exist build mkdir build
if not exist dist mkdir dist
set CF=/nologo /O1 /MT /GS- /GR- /EHs-c- /W3 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS
set LF=/link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'"

rem game driver code: its own unit, C++17 (the vendored Raw Accel headers need it)
cl %CF% /std:c++17 /c /Fobuild\game_driver.obj src\game_driver.cpp || exit /b 1

rc /nologo /fo build\app.res src\app.rc || exit /b 1
cl %CF% /Fobuild\ src\bddpi.cpp build\game_driver.obj build\app.res /Fe:build\BDDpi.exe %LF% || exit /b 1

rem the bundled Raw Accel files must be exactly the official signed ones (tag v1.7.1, signed\x64)
call :sha third_party\rawaccel\x64\installer.exe a102090ca005f5db8bb042b0ac84ddd1901fd021b03bc6e23289149fccf73114 || exit /b 1
call :sha third_party\rawaccel\x64\uninstaller.exe 32013a0b17355c680f573d30d6dc5f34acbdfbbb0aa0568052ca283b53625e7a || exit /b 1
call :sha third_party\rawaccel\x64\driver\rawaccel.sys 8a62c4deef2774b43a7363b352eda79897533a1080c9c26ffeff0559e43358d7 || exit /b 1

rc /nologo /fo build\setup.res src\setup.rc || exit /b 1
cl %CF% /Fobuild\ src\setup.cpp build\game_driver.obj build\setup.res /Fe:dist\BD-DPI-Setup.exe %LF% || exit /b 1

echo.
echo Done:  dist\BD-DPI-Setup.exe
exit /b 0

:sha
rem certutil is part of every Windows (PowerShell's Get-FileHash is missing on some build machines)
set "GOT="
for /f "skip=1 delims=" %%h in ('certutil -hashfile "%~1" SHA256') do if not defined GOT set "GOT=%%h"
set "GOT=%GOT: =%"
if /i not "%GOT%"=="%~2" (echo SHA-256 mismatch: %~1 & exit /b 1)
exit /b 0
