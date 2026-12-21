@echo off
setlocal
cd /d "%~dp0"
if not defined VSCMD_VER call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
fxc /nologo /T cs_5_0 /E paint /O3 /Fh build\paint.h /Vn paintCode figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBands /O3 /Fh build\paintBands.h /Vn bandCode figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintClip /O3 /Fh build\paintClip.h /Vn clipCode figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBandsClip /O3 /Fh build\paintBandsClip.h /Vn clipBandCode figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paint /O3 /Fh ref\paint.h /Vn paintCode ref\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBands /O3 /Fh ref\paintBands.h /Vn bandCode ref\figures.hlsl || exit /b 1
cl /nologo /std:c++20 /MT /O2 /utf-8 /EHsc /W4 /DNOMINMAX /Ibuild probe.cpp d3d11.lib /Fo:build\probe.obj /Fe:build\probe.exe || exit /b 1
build\probe.exe || exit /b 1
build\probe.exe fallback || exit /b 1


