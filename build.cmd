@echo off
setlocal
cd /d "%~dp0"
set "here=%~dp0"
set "here=%here:~0,-1%"
call "%~dp0tools\vcvars.cmd" >nul || exit /b 1
if not exist build\minhook mkdir build\minhook
cd build
rem Leave the build time and the folder name out, so the same sources give the same file.
set "same=/Brepro /experimental:deterministic /wd5049 /pathmap:"%here%"=PreviewDirect"
cl /nologo /c /MT /O2 /DNDEBUG %same% ..\third_party\minhook\src\*.c ..\third_party\minhook\src\hde\*.c /Fominhook\ || exit /b 1
fxc /nologo /T vs_5_0 /E quad /O3 /Fh quad.h /Vn quadCode ..\src\shaders\present.hlsl || exit /b 1
fxc /nologo /T ps_5_0 /E pixel /O3 /Fh pixel.h /Vn pixelCode ..\src\shaders\present.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paint /O3 /Fh paint.h /Vn paintCode ..\src\shaders\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBands /O3 /Fh paintBands.h /Vn bandCode ..\src\shaders\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintClip /O3 /Fh paintClip.h /Vn clipCode ..\src\shaders\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBandsClip /O3 /Fh paintBandsClip.h /Vn clipBandCode ..\src\shaders\figures.hlsl || exit /b 1
for %%s in (fillEdge strokeEdge glyph) do fxc /nologo /T vs_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode ..\src\shaders\text.hlsl || exit /b 1
for %%s in (fillArea strokeArea glyphColor) do fxc /nologo /T ps_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode ..\src\shaders\text.hlsl || exit /b 1
set "CL=/nologo /std:c++20 /MT /O2 /utf-8 /EHsc /W4 /wd4828 %same% /DNOMINMAX /DUNICODE /D_UNICODE /I. /I..\src /I..\src\avihook /I..\src\avihook\image /I..\src\nested /I..\third_party\aviutl2_sdk /I..\third_party\minhook\include"
cl /c ..\src\avihook\image\pe.cpp ..\src\avihook\image\pattern.cpp || exit /b 1
lib /nologo /Brepro /out:avihook.lib pe.obj pattern.obj minhook\*.obj || exit /b 1
cl ..\tests\tests.cpp d3d11.lib d2d1.lib dwrite.lib user32.lib avihook.lib /Fe:tests.exe || exit /b 1
.\tests.exe || exit /b 1
rc /nologo /fo settings.res ..\src\settings.rc || exit /b 1
cl /LD ..\src\plugin.cpp ..\src\nested\scene_hooks.cpp ..\src\nested\gpu_image.cpp ..\src\nested\hook.cpp ..\src\nested\log.cpp ..\src\avihook\image\finder.cpp ..\src\avihook\image\rtti.cpp settings.res avihook.lib user32.lib d3d11.lib /link /Brepro /OUT:PreviewDirect.aux2 || exit /b 1
