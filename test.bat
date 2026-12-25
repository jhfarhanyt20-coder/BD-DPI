@echo off
rem Builds and runs the update-rule and game-driver tests (exit code 0 = passed).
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
:ready
if not exist build mkdir build
cl /nologo /O1 /W3 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /Fobuild\ tests\update_test.cpp /Fe:build\update_test.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
build\update_test.exe || exit /b 1
cl /nologo /O1 /W3 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /Fobuild\ tests\pointer_test.cpp /Fe:build\pointer_test.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
build\pointer_test.exe || exit /b 1
cl /nologo /O1 /W3 /utf-8 /Fobuild\ tests\steps_test.cpp /Fe:build\steps_test.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
build\steps_test.exe || exit /b 1
cl /nologo /O1 /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /Fobuild\ tests\game_driver_test.cpp /Fe:build\game_driver_test.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
build\game_driver_test.exe
