@echo off
rem Load the newest installed MSVC x64 environment into the calling script.
if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" exit /b 0
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "vsroot="
if exist "%vswhere%" for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vsroot=%%i"
if not defined vsroot (
  echo MSVC x64 build tools not found. Install the C++ workload of Visual Studio or Build Tools. 1>&2
  exit /b 1
)
call "%vsroot%\VC\Auxiliary\Build\vcvars64.bat"
