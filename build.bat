@echo off
rem Builds build\BDDpi.exe and the installer dist\BD-DPI-Setup.exe (MSVC Build Tools, x64).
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

rc /nologo /fo build\app.res src\app.rc || exit /b 1
cl %CF% /Fobuild\ src\bddpi.cpp build\app.res /Fe:build\BDDpi.exe %LF% || exit /b 1

rc /nologo /fo build\setup.res src\setup.rc || exit /b 1
cl %CF% /Fobuild\ src\setup.cpp build\setup.res /Fe:dist\BD-DPI-Setup.exe %LF% || exit /b 1

echo.
echo Done:  dist\BD-DPI-Setup.exe
