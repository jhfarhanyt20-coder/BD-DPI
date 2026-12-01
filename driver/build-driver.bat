@echo off
rem Builds driver\out\bddpi_mouse.sys (KMDF 1.15, x64) with the Windows Driver Kit.
rem Needs: Visual Studio / Build Tools (C++ x64) and the WDK matching the installed SDK.
rem The result is NOT signed: it loads only with test signing on, or after signing
rem (see driver\README.md).
setlocal enabledelayedexpansion
cd /d "%~dp0"
where cl >nul 2>nul && goto :ready
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :fallback
for /f "usebackq tokens=*" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if defined VSDIR if exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
:fallback
where cl >nul 2>nul || call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
where cl >nul 2>nul || (echo Visual Studio C++ Build Tools not found. & exit /b 1)
:ready
set "KITS=%ProgramFiles(x86)%\Windows Kits\10"
set "KVER="
for /f "delims=" %%v in ('dir /b /ad /o-n "%KITS%\Include" 2^>nul') do if not defined KVER if exist "%KITS%\Include\%%v\km\ntddk.h" set "KVER=%%v"
if not defined KVER (echo Windows Driver Kit not found: install it, then run this again. & exit /b 1)
set "KMDF=1.15"
set "WDFINC=%KITS%\Include\wdf\kmdf\%KMDF%"
set "WDFLIB=%KITS%\Lib\wdf\kmdf\x64\%KMDF%"
if not exist "%WDFINC%\wdf.h" (echo KMDF %KMDF% headers not found in the WDK. & exit /b 1)
if not exist out mkdir out

set CF=/nologo /c /kernel /W4 /WX /O2 /GS /Gy /Zi /Zp8 /GR- /EHs-c- /wd4324 /D_AMD64_ /D_WIN64 /DAMD64 /DNTDDI_VERSION=0x0A000000 /D_WIN32_WINNT=0x0A00 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=15
cl %CF% /I"%KITS%\Include\%KVER%\km" /I"%KITS%\Include\%KVER%\shared" /I"%KITS%\Include\%KVER%\km\crt" /I"%WDFINC%" /Foout\ bddpi-mouse\bddpi_mouse.c || exit /b 1

link /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /ENTRY:FxDriverEntry /NODEFAULTLIB /RELEASE /OPT:REF /OPT:ICF /INTEGRITYCHECK /DEBUG ^
  /LIBPATH:"%KITS%\Lib\%KVER%\km\x64" /LIBPATH:"%WDFLIB%" ^
  out\bddpi_mouse.obj ntoskrnl.lib hal.lib wmilib.lib wdmsec.lib BufferOverflowFastFailK.lib WdfLdr.lib WdfDriverEntry.lib ^
  /OUT:out\bddpi_mouse.sys || exit /b 1
echo.
echo Built: driver\out\bddpi_mouse.sys  (unsigned)
