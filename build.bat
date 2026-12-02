@echo off
rem Builds Echo.exe with the Visual Studio C++ build tools.
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Visual Studio Installer not found. Install "Build Tools for Visual Studio" with the C++ workload.
  exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo No Visual Studio install with the C++ tools was found.
  exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

if not exist build mkdir build
if not exist res mkdir res

set "CFLAGS=/nologo /std:c++17 /O2 /EHsc /W3 /utf-8 /MT /DUNICODE /D_UNICODE /DNDEBUG"

rem 1. Logo -> icon
cl %CFLAGS% /Fobuild\ /Febuild\makeicon.exe tools\makeicon.cpp src\logo.cpp gdiplus.lib ole32.lib user32.lib || exit /b 1
build\makeicon.exe res\echo.ico res\logo.png || exit /b 1

rem 2. Resources (icon + manifest)
rc /nologo /fo build\echo.res res\echo.rc || exit /b 1

rem 3. Echo.exe
cl %CFLAGS% /Fobuild\ /FeEcho.exe src\main.cpp src\ui.cpp src\input.cpp src\player.cpp src\macro.cpp src\settings.cpp src\webhook.cpp src\logo.cpp src\script.cpp src\vision.cpp src\update.cpp src\macros.cpp build\echo.res ^
  /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib gdiplus.lib comdlg32.lib shell32.lib winmm.lib winhttp.lib urlmon.lib ole32.lib dwmapi.lib || exit /b 1

rem 4. EchoSetup.exe (carries the Echo.exe just built)
rc /nologo /fo build\setup.res res\setup.rc || exit /b 1
cl %CFLAGS% /Fobuild\ /FeEchoSetup.exe tools\setup.cpp src\logo.cpp build\setup.res ^
  /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib gdiplus.lib shell32.lib ole32.lib dwmapi.lib advapi32.lib || exit /b 1

echo.
echo Built %CD%\Echo.exe and %CD%\EchoSetup.exe
