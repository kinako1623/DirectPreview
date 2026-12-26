@echo off
rem Build only what is committed: this repository's HEAD with the commits in deps.txt, cloned into a new folder.
rem Usage: rebuild.cmd FOLDER   The same commits and the same compiler give the same PreviewDirect.aux2.
setlocal
if "%~1"=="" echo Usage: rebuild.cmd FOLDER& exit /b 1
set "out=%~f1"
if exist "%out%" echo "%out%" already exists.& exit /b 1
cd /d "%~dp0"
for /f "tokens=1,2" %%a in (deps.txt) do (
  git clone -q -c advice.detachedHead=false -c core.autocrlf=false --no-checkout "%~dp0..\%%a" "%out%\%%a" || exit /b 1
  git -C "%out%\%%a" checkout -q %%b || exit /b 1
)
git clone -q -c core.autocrlf=false "%~dp0." "%out%\PreviewDirect" || exit /b 1
set "AVIHOOK="
set "NESTED="
set "AVIUTL2_SDK="
if not defined AVIHOOK_VERSIONS set "AVIHOOK_VERSIONS=%~dp0..\AviHook\versions"
call "%out%\PreviewDirect\build.cmd" || exit /b 1
certutil -hashfile "%out%\PreviewDirect\build\PreviewDirect.aux2" SHA256
