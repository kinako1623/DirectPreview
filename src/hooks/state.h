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
// What the hooks share: the state of a playback, its options and counts, and the structures of the host.
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
struct Source {
    void* service;
    UINT w,h,format,count,quality,pad;
    ID3D11Texture2D* texture;
};
static_assert(offsetof(Source,texture)==32);
using Read=uintptr_t(*)(void*,Source*);
using Display=uintptr_t(*)(void*,void*);
Read readOriginal{};
Display displayOriginal{};
const auto base=host::base;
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
Layout layout(void* target) {
    auto p=static_cast<const unsigned char*>(target);
    Layout v{};
    memcpy(&v.window,p+0x38,sizeof(HWND));
    memcpy(&v.box,p+0x50,sizeof(v.box));
    const int* zoom{};
    memcpy(&zoom,p+0xe0,sizeof zoom);
    v.zoom=zoom?*zoom:-1;
    return v;
}
void* panel{};
// Until a playback's first display, reuse the last valid panel so prebuffered frames start small.
// The zoom may have changed while stopped, and a fixed zoom can't show small frames, so read it again.
bool fitted(){
    if(ready)return true;
    if(!bench.seed || layoutKnown || !remembered || !panel || !IsWindow(last.window))return false;
    const auto now=layout(panel);
    return now.window==last.window && now.zoom==0;
}
struct Counts {
    uint64_t requests=0,scaled=0,displayed=0,bytes=0;
    UINT storedW=0,storedH=0,resizes=0,centered=0;
    UINT draws=0,shaderDraws=0,culled=0,clipped=0,cameraCulled=0,cameraClipped=0;
    uint64_t skippedPixels=0;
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
fs::path csv;
EDIT_HANDLE* editor{};
// Only the standard player's video task has this callback in the checked host.
struct VideoTask {
    void* table;
    unsigned char* worker;
    int kind,scene,number;
    unsigned char reserved[60];
    void** callback;
};
static_assert(offsetof(VideoTask,callback)==0x58);
using RenderTask=void(*)(VideoTask*);
RenderTask renderOriginal{};
// Only the vector branch of the built-in figure loader draws once per call.
struct Figure {
    BYTE pad[0x20];
    void* path;
    BYTE file[0x20];
    UINT kind;
};
struct FigureBuffer {
    BYTE pad[0x20];
    void* service;
    UINT w,h,format,reserved;
    ID3D11Texture2D* texture;
    D3D11_TEXTURE2D_DESC desc;
    UINT pad2;
    ID3D11RenderTargetView* target;
    ID3D11ShaderResourceView* resource;
    ID3D11UnorderedAccessView* access;
};
static_assert(offsetof(Figure,kind)==0x48 && offsetof(FigureBuffer,texture)==0x38 && offsetof(FigureBuffer,target)==0x70 && sizeof(FigureBuffer)==0x88);
void* hostAlloc(size_t size){return reinterpret_cast<void*(*)(size_t)>(host::at<0x2eb4c4>())(size);}
FigureBuffer* newBuffer(UINT w,UINT h,UINT format){
    const auto memory=hostAlloc(sizeof(FigureBuffer));
    memset(memory,0,sizeof(FigureBuffer));
    return reinterpret_cast<FigureBuffer*(*)(void*,UINT,UINT,UINT)>(host::at<0x1f4850>())(memory,w,h,format);
}
ID3D11DeviceContext* hostContext(){return *reinterpret_cast<ID3D11DeviceContext**>(*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>())+0x110);}
template<class T>T field(const void* p,size_t pos=0){
    T value;memcpy(&value,static_cast<const BYTE*>(p)+pos,sizeof(T));return value;
}
}
