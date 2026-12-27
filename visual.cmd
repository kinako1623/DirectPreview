@echo off
setlocal
cd /d "%~dp0"
call "%~dp0vcvars.cmd" >nul || exit /b 1
rem Run build.cmd first: it makes avihook.lib.
set "src=..\.."
if "%1"=="ref" set "src=..\..\trial-0.6.3"
if not exist check\%1 mkdir check\%1
cd check\%1
fxc /nologo /T vs_5_0 /E quad /O3 /Fh quad.h /Vn quadCode %src%\present.hlsl || exit /b 1
fxc /nologo /T ps_5_0 /E pixel /O3 /Fh pixel.h /Vn pixelCode %src%\present.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paint /O3 /Fh paint.h /Vn paintCode %src%\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBands /O3 /Fh paintBands.h /Vn bandCode %src%\figures.hlsl || exit /b 1
set "more="
if "%src%"=="..\.." (
set more=..\..\nested\scene_hooks.cpp ..\..\nested\gpu_image.cpp ..\..\nested\hook.cpp ..\..\nested\log.cpp ..\..\avihook\image\finder.cpp ..\..\avihook\image\rtti.cpp settings.res
rc /nologo /fo settings.res %src%\settings.rc || exit /b 1
fxc /nologo /T cs_5_0 /E paintClip /O3 /Fh paintClip.h /Vn clipCode %src%\figures.hlsl || exit /b 1
fxc /nologo /T cs_5_0 /E paintBandsClip /O3 /Fh paintBandsClip.h /Vn clipBandCode %src%\figures.hlsl || exit /b 1
for %%s in (fillEdge strokeEdge glyph) do fxc /nologo /T vs_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode %src%\text.hlsl || exit /b 1
for %%s in (fillArea strokeArea glyphColor) do fxc /nologo /T ps_5_0 /E %%s /O3 /Fh %%s.h /Vn %%sCode %src%\text.hlsl || exit /b 1
)
set "CL=/nologo /std:c++20 /MT /O2 /utf-8 /EHsc /W4 /wd4828 /DNOMINMAX /DUNICODE /D_UNICODE /DPREVIEW_PIXEL_CHECK /I. /I%src% /I..\..\avihook /I..\..\avihook\image /I..\..\nested /I..\..\sdk /I..\..\third_party\minhook\include"
if "%1"=="whole" set "CL=%CL% /DPREVIEW_UNCLIPPED"
cl /LD %src%\plugin.cpp %more% ..\..\build\avihook.lib user32.lib d3d11.lib /link /OUT:PreviewDirect.aux2 || exit /b 1

