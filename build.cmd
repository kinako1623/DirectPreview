@echo off
setlocal
cd /d "%~dp0"
if not defined AVIHOOK set "AVIHOOK=%~dp0..\AviHook"
if not defined NESTED set "NESTED=%~dp0..\NestedSceneBoost\src"
if not defined AVIUTL2_SDK set "AVIUTL2_SDK=%~dp0sdk"
for %%i in ("%AVIHOOK%") do set "AVIHOOK=%%~fi"
for %%i in ("%NESTED%") do set "NESTED=%%~fi"
set "here=%~dp0"
set "here=%here:~0,-1%"
call "%AVIHOOK%\vcvars.cmd" >nul || exit /b 1
if not exist build mkdir build
cd build
rem Leave the build time and the folder names out, so the same sources give the same file.
set "same=/Brepro /experimental:deterministic /wd5049 /pathmap:"%here%"=PreviewDirect /pathmap:"%AVIHOOK%"=AviHook /pathmap:"%NESTED%"=NestedSceneBoost"
cmake -S "%AVIHOOK%" -B avihook -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="/DWIN32 /D_WINDOWS /EHsc /Brepro" -DCMAKE_C_FLAGS="/DWIN32 /D_WINDOWS /Brepro" >nul || exit /b 1
cmake --build avihook --target avihook || exit /b 1
set "libs=avihook\avihook.lib avihook\minhook\minhook.x64.lib"
fxc /nologo /T vs_5_0 /E quad /O3 /Fh quad.h /Vn quadCode ..\present.hlsl || exit /b 1
fxc /nologo /T ps_5_0 /E pixel /O3 /Fh pixel.h /Vn pixelCode ..\present.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paint /O3 /Fh paint.h /Vn paintCode ..\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBands /O3 /Fh paintBands.h /Vn bandCode ..\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintClip /O3 /Fh paintClip.h /Vn clipCode ..\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBandsClip /O3 /Fh paintBandsClip.h /Vn clipBandCode ..\figures.hlsl || exit /b 1
for %%s in (fillEdge strokeEdge glyph) do fxc /nologo /T vs_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode ..\text.hlsl || exit /b 1
for %%s in (fillArea strokeArea glyphColor) do fxc /nologo /T ps_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode ..\text.hlsl || exit /b 1
set "CL=/nologo /std:c++20 /MT /O2 /utf-8 /EHsc /W4 /wd4828 %same% /DNOMINMAX /DUNICODE /D_UNICODE /I. /I"%AVIHOOK%" /I"%AVIHOOK%\image" /I"%AVIHOOK%\third_party\minhook\include" /I"%AVIUTL2_SDK%" /I"%NESTED%""
cl ..\tests.cpp d3d11.lib d2d1.lib dwrite.lib user32.lib %libs% /Fe:tests.exe || exit /b 1
.\tests.exe || exit /b 1
rc /nologo /fo settings.res ..\settings.rc || exit /b 1
cl /LD ..\plugin.cpp "%NESTED%\scene_hooks.cpp" "%NESTED%\gpu_image.cpp" "%NESTED%\hook.cpp" "%NESTED%\log.cpp" "%AVIHOOK%\image\finder.cpp" "%AVIHOOK%\image\rtti.cpp" settings.res %libs% user32.lib d3d11.lib /link /Brepro /OUT:PreviewDirect.aux2 || exit /b 1
cl /LD ..\meter.cpp %libs% user32.lib /link /Brepro /OUT:PreviewMeter.aux2 || exit /b 1
copy /y "%AVIHOOK%\third_party\minhook\LICENSE.txt" MinHook-LICENSE.txt >nul || exit /b 1
copy /y "%AVIUTL2_SDK%\license.txt" AviUtl2-SDK-LICENSE.txt >nul || exit /b 1
