#pragma once
// These come before the state below, whose short names they use for their own.
#include "present.h"
#include "figures.h"
#include "text.h"
#include "tags.h"
#include "models.h"
#include "scripts.h"
#include "shaders.h"
#include "host.h"
#include "feature.h"
#include "state.hooks.h"
#include "playback.hooks.h"
#include "plugin2.h"
#include <dwrite_2.h>
#include <intrin.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <optional>
#include <regex>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
namespace {
#define PREVIEW_VERSION L"0.17.3"
// What the hooks share: the state of a playback, its options and counts, and the structures of the host.
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
using targets::Target;
using pictures::Picture;
using memories::Memory;
using contexts::Context;
using gpu::FigureBuffer;
avihook::Group* hooks{};
std::atomic<bool> direct{true};
std::mutex gate;
// Submitting a figure or a text uses the host context. Presentation uses a separate
// device and must not wait for a figure to get a texture from the host.
std::mutex figureGate;
preview::Queue queue;
preview::Screen screen;
bool ready=false,failed=false,layoutKnown=false,preload=false,remembered=false;
int failure=0;
// Switches read from PreviewBench.flag at each playback, for A/B runs in one build.
struct BenchOptions { bool seed=true,recover=true,verify=false,clock=false,commands=false,counts=false,trace=false; } bench;
// A busy GPU can miss one deadline. Leave the GPU path only after three failures in a row.
int sendFailures=0,drawFailures=0;
bool persistent(int& count){return ++count>=3 || !bench.recover;}
std::atomic<bool> gpuFigures{false},gpuTexts{false},gpuStrokes{true};
preview::FigurePainter painter;
preview::TextPainter textPainter;
struct Layout {
    HWND window;
    preview::Rect box;
    int zoom;
    bool valid() const {
        RECT r{};
        return window && GetWindowThreadProcessId(window,nullptr)==GetCurrentThreadId() &&
            zoom==0 && GetClientRect(window,&r) && box.x>=0 && box.y>=0 && box.w>0 && box.h>0 &&
            box.w<=r.right && box.h<=r.bottom && box.x<=r.right-box.w && box.y<=r.bottom-box.h;
    }
};
Layout last{};
Layout layout(display::Panel* target) {
    auto p=reinterpret_cast<const unsigned char*>(target);
    Layout v{};
    // Layout::valid() finds out if these two have moved.
    memcpy(&v.window,p+0x38,sizeof(HWND));
    memcpy(&v.box,p+0x50,sizeof(v.box));
    v.zoom=target->zoom()?*target->zoom():-1;
    return v;
}
display::Panel* panel{};
std::atomic<int> playerKind{0}; // the host plays the project and a scene in panels of their own
int panelKind=0;
// Until a playback's first display, reuse the last valid panel so prebuffered frames start small.
// Its size and zoom may have changed while stopped, and a fixed zoom can't show small frames, so read them again.
bool fitted(){
    if(ready)return true;
    if(!bench.seed || layoutKnown || !remembered || playerKind!=panelKind || !panel || !IsWindow(last.window))return false;
    const auto now=layout(panel);
    if(now.window!=last.window || now.zoom!=0)return false;
    last.box=now.box;
    return true;
}
struct Counts {
    uint64_t requests=0,scaled=0,displayed=0,bytes=0;
    UINT storedW=0,storedH=0,resizes=0,centered=0;
    UINT draws=0,shaderDraws=0;
    UINT texts=0,mixedTexts=0;
    // Benchmark only: how unevenly the pictures were shown.
    double drift=0,longest=0;
    UINT format=0;
    uint64_t seeded=0,dropped=0,gpuFrames=0;
    double gpuMs=0;
    // Benchmark only: host video tasks, wall time and the render thread's own CPU cycles.
    uint64_t tasks=0,taskCycles=0,readCycles=0;
    DWORD renderThread=0;
    double taskMs=0;
    uint64_t sent=0,presented=0,missed=0,mapped=0;
    double ms=0;
    Clock::time_point start{},first{},last{};
    double startupMs() const {
        return displayed?std::chrono::duration<double,std::milli>(first-start).count():0;
    }
    double fps() const {
        auto sec=std::chrono::duration<double>(last-first).count();
        return sec>0?(displayed-1)/sec:0;
    }
};
Counts stats,previous;
std::atomic<bool> watching{};
double frameMs=0;
fs::path csv; // empty without PreviewBench.flag
EDIT_HANDLE* editor{};
fs::path hostFile(){
    wchar_t file[32768]{};
    const auto n=GetModuleFileNameW(nullptr,file,32768);
    return n && n<32768?file:L"";
}
constexpr size_t bufferSize=0x88; // of a FigureBuffer
FigureBuffer* newBuffer(UINT w,UINT h,UINT format){
    constexpr size_t room=bufferSize+0x100; // it may have grown
    const auto memory=gpu::alloc(room);
    memset(memory,0,room);
    return gpu::makeFigureBuffer(memory,w,h,format);
}
ID3D11DeviceContext* hostContext(){return gpu::service()->context();}
}
