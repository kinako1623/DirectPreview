@echo off
setlocal
rem "build.cmd bench" makes a plugin with the tools for measuring, in build-bench. It is not for giving out.
set "to=build"
set "bench="
if "%~1"=="bench" set "to=build-bench"& set "bench=/DPREVIEW_BENCH"
cd /d "%~dp0"
set "here=%~dp0"
set "here=%here:~0,-1%"
call "%~dp0tools\vcvars.cmd" >nul || exit /b 1
if not exist %to%\minhook mkdir %to%\minhook
cd %to%
rem Leave the build time and the folder name out, so the same sources give the same file.
set "same=/Brepro /experimental:deterministic /wd5049 /pathmap:"%here%"=DirectPreview"
cl /nologo /MP /c /MT /O2 /DNDEBUG %same% ..\third_party\minhook\src\*.c ..\third_party\minhook\src\hde\*.c /Fominhook\ || exit /b 1
set "hlsl=..\src\core\shaders"
fxc /nologo /T vs_5_0 /E quad /O3 /Fh quad.h /Vn quadCode %hlsl%\present.hlsl || exit /b 1
fxc /nologo /T ps_5_0 /E pixel /O3 /Fh pixel.h /Vn pixelCode %hlsl%\present.hlsl || exit /b 1
fxc /nologo /T ps_5_0 /E samePixel /O3 /Fh samePixel.h /Vn samePixelCode %hlsl%\present.hlsl || exit /b 1
for %%s in (fullEdge emptyEdge curveBand cornerBand figureAll) do fxc /nologo /T vs_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode %hlsl%\figures.hlsl || exit /b 1
for %%s in (fullArea emptyArea bandArea allArea) do fxc /nologo /T ps_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode %hlsl%\figures.hlsl || exit /b 1
for %%s in (fillEdge strokeEdge glyph) do fxc /nologo /T vs_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode %hlsl%\text.hlsl || exit /b 1
for %%s in (fillArea strokeArea glyphColor) do fxc /nologo /T ps_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode %hlsl%\text.hlsl || exit /b 1
rem A file may include what is in a layer below its own: core, host, features, app. The tests include every header of core
rem and do not get the folders of the others, so core cannot use them. The features see neither one another nor the app.
set "CL=/nologo /MP /std:c++20 /MT /O2 /utf-8 /EHsc /W4 /wd4828 %same% %bench% /DNOMINMAX /DUNICODE /D_UNICODE /I. /I..\src\core /I..\src\avihook /I..\src\avihook\image /I..\third_party\minhook\include"
cl /c ..\src\avihook\image\pe.cpp ..\src\avihook\image\pattern.cpp || exit /b 1
lib /nologo /Brepro /out:avihook.lib pe.obj pattern.obj minhook\*.obj || exit /b 1
cl ..\tests\tests.cpp d3d11.lib d2d1.lib dwrite.lib user32.lib gdi32.lib avihook.lib /Fe:tests.exe || exit /b 1
.\tests.exe || exit /b 1
set "CL=%CL% /I..\src\host /I..\third_party\aviutl2_sdk"
set "f=..\src\features"
cl /c %f%\display\display.cpp %f%\drawing\drawing.cpp %f%\pictures\pictures.cpp %f%\pictures\scene.cpp %f%\meshes\meshes.cpp %f%\scripts\scripts.cpp || exit /b 1
rc /nologo /i %f% /fo settings.res ..\src\app\settings.rc || exit /b 1
cl /LD /I%f% ..\src\app\plugin.cpp display.obj drawing.obj pictures.obj scene.obj meshes.obj scripts.obj settings.res avihook.lib user32.lib advapi32.lib d3d11.lib /link /Brepro /OUT:DirectPreview.aux2 || exit /b 1
