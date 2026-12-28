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
#define PREVIEW_VERSION L"0.17.3"
// What the hooks share: the state of a playback, its options and counts, and the structures of the host.
namespace fs=std::filesystem;
using host::See;
using Clock=std::chrono::steady_clock;
template<class T>T field(const void* p,size_t pos=0){
    T value;memcpy(&value,static_cast<const BYTE*>(p)+pos,sizeof(T));return value;
}
// The structures of the host have no members here, only the places that its code gives away.
struct Structure {
    template<class T>T& member(uint32_t at) const {return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(this)+at);}
};
struct Target:Structure { // what the host draws a frame to
    using Members=host::Layout<See<0x1f0c40,0x8>,See<0x1f0c40,0xc>,See<0x1f0c40,0x14>,See<0x1f0c40,0x20,2>>;
    void*& service() const {return member<void*>(0);}
    UINT& w() const {return member<UINT>(Members::at<0x8>());}
    UINT& h() const {return member<UINT>(Members::at<0xc>());}
    UINT& format() const {return member<UINT>(Members::at<0x10>());}
    UINT& samples() const {return member<UINT>(Members::at<0x14>());}
    ID3D11Texture2D*& texture() const {return member<ID3D11Texture2D*>(Members::at<0x20>());}
};
struct Picture:Structure { // decoded, in memory
    using Members=host::Layout<See<0x1e6320,0x4,2>,See<0x1e6320,0x8>,See<0x1e6320,0xc>,See<0x1e6320,0x10,1>>;
    UINT& w() const {return member<UINT>(0);}
    UINT& h() const {return member<UINT>(Members::at<0x4>());}
    UINT& stride() const {return member<UINT>(Members::at<0x8>());}
    UINT& format() const {return member<UINT>(Members::at<0xc>());}
    void*& data() const {return member<void*>(Members::at<0x10>());} // the start of a Memory
};
using Read=uintptr_t(*)(void*,Target*);
using Display=uintptr_t(*)(void*,void*);
Read readOriginal{};
Display displayOriginal{};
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
using Panel=host::Layout<See<0x830e0,0xb8>,See<0x830e0,0xe8>>;
Layout layout(void* target) {
    auto p=static_cast<const unsigned char*>(target);
    Layout v{};
    // Layout::valid() finds out if these two have moved.
    memcpy(&v.window,p+0x38,sizeof(HWND));
    memcpy(&v.box,p+0x50,sizeof(v.box));
    const int* zoom{};
    memcpy(&zoom,p+Panel::at<0xe0>(),sizeof zoom);
    v.zoom=zoom?*zoom:-1;
    return v;
}
void* panel{};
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
struct Figure:Structure {
    using Members=host::Layout<See<0x29bad0,0x20,1>,See<0x29bad0,0x48>>;
    void*& path() const {return member<void*>(Members::at<0x20>());}
    UINT& kind() const {return member<UINT>(Members::at<0x48>());}
};
struct FigureBuffer:Structure {
    static constexpr size_t size=0x88;
    using Members=host::Layout<See<0x1f4850,0x20>,See<0x1f4850,0x28>,See<0x1f4850,0x2c>,See<0x1f4850,0x30>,See<0x1f4850,0x38>,See<0x1f4850,0x40>,
        See<0x1f4850,0x70>,See<0x1f4850,0x78>,See<0x1f4850,0x80>,See<0x1f55f0,0x70>,See<0x1f5510,0x78>,See<0x1f56c0,0x80>,See<0x1f56c0,0x38>>;
    void*& service() const {return member<void*>(Members::at<0x20>());}
    UINT& w() const {return member<UINT>(Members::at<0x28>());}
    UINT& h() const {return member<UINT>(Members::at<0x2c>());}
    UINT& format() const {return member<UINT>(Members::at<0x30>());}
    ID3D11Texture2D*& texture() const {return member<ID3D11Texture2D*>(Members::at<0x38>());}
    D3D11_TEXTURE2D_DESC& desc() const {return member<D3D11_TEXTURE2D_DESC>(Members::at<0x40>());}
    ID3D11RenderTargetView*& target() const {return member<ID3D11RenderTargetView*>(Members::at<0x70>());}
    ID3D11ShaderResourceView*& resource() const {return member<ID3D11ShaderResourceView*>(Members::at<0x78>());}
    ID3D11UnorderedAccessView*& access() const {return member<ID3D11UnorderedAccessView*>(Members::at<0x80>());}
};
void* hostAlloc(size_t size){return reinterpret_cast<void*(*)(size_t)>(host::at<0x2eb4c4>())(size);}
FigureBuffer* newBuffer(UINT w,UINT h,UINT format){
    constexpr size_t room=FigureBuffer::size+0x100; // it may have grown
    const auto memory=hostAlloc(room);
    memset(memory,0,room);
    return reinterpret_cast<FigureBuffer*(*)(void*,UINT,UINT,UINT)>(host::at<0x1f4850>())(memory,w,h,format);
}
using Service=host::Layout<See<0x1f2b30,0x110>,See<0x1ebc40,0x120>,See<0x1f2b30,0x138>>;
ID3D11DeviceContext* hostContext(){return *reinterpret_cast<ID3D11DeviceContext**>(*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>())+Service::at<0x110>());}
using Context=host::Layout<See<0x12c6e0,0xc>,See<0x12c6e0,0x10,3>,See<0x12c6e0,0x40,2>,See<0x12c6e0,0x50>,
    See<0x136ca0,0x118,1>,See<0x294300,0x118>>; // what a filter draws with
}
