@echo off
rem Build only what is committed: this repository's HEAD, cloned into a new folder.
rem Usage: rebuild.cmd FOLDER   The same commit and the same compiler give the same DirectPreview.aux2.
setlocal
if "%~1"=="" echo Usage: rebuild.cmd FOLDER& exit /b 1
set "out=%~f1"
if exist "%out%" echo "%out%" already exists.& exit /b 1
cd /d "%~dp0"
git clone -q -c core.autocrlf=false "%~dp0." "%out%" || exit /b 1
if not defined AVIHOOK_VERSIONS if exist "%~dp0..\AviHook\versions" set "AVIHOOK_VERSIONS=%~dp0..\AviHook\versions"
call "%out%\build.cmd" || exit /b 1
certutil -hashfile "%out%\build\DirectPreview.aux2" SHA256
