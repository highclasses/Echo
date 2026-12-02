@echo off
rem Publishes a new Echo release on GitHub. Everyone's Echo offers the update the next time it opens.
rem   1. Bump ECHO_VERSION and ECHO_VERSION_NUM in src\version.h
rem   2. Write what changed in notes.md (shown in the "Update available" window)
rem   3. Run release.bat
setlocal
cd /d "%~dp0"

for /f "tokens=3" %%v in ('findstr /c:"#define ECHO_VERSION " src\version.h') do set "VER=%%~v"
if not defined VER ( echo Couldn't read ECHO_VERSION from src\version.h & exit /b 1 )

gh release view v%VER% >nul 2>&1 && ( echo v%VER% is already released. Bump the version in src\version.h first. & exit /b 1 )

call "%~dp0build.bat" || exit /b 1

if not exist notes.md ( echo Fixes and improvements.> notes.md )
git add -A && git commit -q -m "Echo %VER%"
git push -q || exit /b 1
gh release create v%VER% Echo.exe EchoSetup.exe --title "Echo %VER%" --notes-file notes.md || exit /b 1

echo.
echo Released Echo %VER%. Send people EchoSetup.exe, or the release page link.
