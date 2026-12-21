#include "present.h"
#include "figures.h"
#include "hooks.h"
#include "compatibility.h"
#include "plugin2.h"
#include <intrin.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <optional>
#include <filesystem>
namespace {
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
const auto base=reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
avihook::Group* hooks{};
std::atomic<bool> direct{true};
// Off by default: replayed frames can hide changes the host can't report, such as scripts and external files.
std::atomic<bool> proxyEnabled{false};
std::mutex gate;
// Submitting a figure uses the host context. Presentation uses a separate
// device and must not wait for a figure to get a texture from the host.
std::mutex figureGate;
preview::Queue queue;
preview::Screen screen;
bool ready=false,failed=false,layoutKnown=false,preload=false,remembered=false;
int failure=0;
// Switches read from PreviewBench.flag at each playback, for A/B runs in one build.
struct BenchOptions { bool seed=true,recover=true,verify=false; } bench;
// A busy GPU can miss one deadline. Leave the GPU path only after three failures in a row.
int sendFailures=0,drawFailures=0;
bool persistent(int& count){return ++count>=3 || !bench.recover;}
std::atomic<bool> gpuFigures{false};
preview::FigurePainter painter;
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
    UINT jobs=0,hits=0,used=0,created=0;
    UINT draws=0,shaderDraws=0,culled=0,clipped=0,cameraCulled=0,cameraClipped=0;
    uint64_t skippedPixels=0;
    double renderMs=0;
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
struct RenderTag {
    int number=-1;
    uint64_t generation{};
};
RenderTag rendering;
thread_local Source proxySource{};
// AviUtl2 2.1.22. Only the vector branch of the built-in figure loader draws once per call.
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
    BYTE tail[0x48];
};
static_assert(offsetof(Figure,kind)==0x48 && offsetof(FigureBuffer,texture)==0x38 && sizeof(FigureBuffer)==0x88);
using DrawFigure=FigureBuffer**(*)(Figure*,FigureBuffer**,void*,UINT,UINT,const float*,float,BYTE,UINT);
DrawFigure drawOriginal{};
// A draw has no transform of its own. Keep the input context only within
// this one synchronous loader call, including when scenes are nested.
using LoadFigure=FigureBuffer**(*)(void*,FigureBuffer**,void*);
LoadFigure loadOriginal{};
template<class T>T field(const void* p,size_t pos=0){
    T value;memcpy(&value,static_cast<const BYTE*>(p)+pos,sizeof(T));return value;
}
struct FigureInput { void* effect; FigureBuffer** out; void* ctx; bool keepNative; };
thread_local FigureInput input{};
FigureBuffer** loadFigure(void* self,FigureBuffer** out,void* ctx){
    struct Restore { FigureInput prev; ~Restore(){input=prev;} } restore{input};
    input={};
    if(_ReturnAddress()==base+0x294b6e && ctx){
        // The play event can arrive while the host is already drawing the
        // first frame. Finish an in-progress native pass in the same mode.
        struct Pass {
            void* scene; UINT frame; uint64_t renderingId;
            bool operator==(const Pass&) const =default;
        };
        thread_local Pass native{};
        Pass pass{field<void*>(ctx),field<UINT>(ctx,0xc),field<uint64_t>(ctx,0x30)};
        if(!watching)native=pass;
        input={self,out,ctx,pass==native};
    }
    return loadOriginal(self,out,ctx);
}
// Never evaluate expressions, scripts or random movement a second time.
bool plainNumber(const BYTE* item){
    auto motion=field<const BYTE*>(item,0x68);
    if(!motion || (field<UINT>(item,0xc0)&8))return false;
    auto vt=field<const BYTE*>(motion);
    return vt==base+0x4a3a00 || vt==base+0x4a3a70 || vt==base+0x4a45d8;
}
preview::Visibility figureVisibility(void* scene,UINT w,UINT h,preview::Crop& crop,bool& camera){
    constexpr auto full=preview::Visibility::full;
    auto ctx=input.ctx;
    if(!ctx || field<void*>(ctx)!=scene || !input.effect || field<void*>(input.effect)!=base+0x4a9f68)return full;
    // Only a single layer with a standard output and a known target.
    // A group, a deformation, a secondary pass or a light may need pixels
    // that are outside the view at the time the source is drawn.
    auto obj=field<BYTE*>(ctx,0x40), targets=field<BYTE*>(ctx,0x70), target=field<BYTE*>(ctx,0xd0);
    if(!obj || !targets || !target || field<UINT>(target,8)-1>=16384 || field<UINT>(target,12)-1>=16384 ||
       field<UINT>(ctx,0x16c) || field<WORD>(ctx,0x172) || field<UINT>(ctx,0x174) ||
       field<BYTE>(ctx,0x38) || field<UINT>(ctx,0xc0) || field<UINT>(ctx,0xc8) ||
       field<void*>(target,0x98)!=field<void*>(target,0xa0) ||
       field<void*>(target,0xb0)!=field<void*>(target,0xb8))return full;
    for(UINT pos:{0xe8u,0xf8u,0x108u,0x118u,0x128u,0x138u,0x148u,0x150u})
        if(field<void*>(ctx,pos))return full;
    auto first=field<BYTE*>(targets);
    if(!first || field<BYTE*>(targets,8)!=first+16 || field<void*>(first)!=obj)return full;
    if(auto cam=field<BYTE*>(ctx,0xd8)){
        auto effects=field<BYTE*>(cam,0x18);
        if(!effects || effects==field<BYTE*>(cam,0x20))return full;
        auto effect=field<BYTE*>(effects);
        if(!effect || field<void*>(effect)!=base+0x4a5e08 || field<float>(effect,0x17a0)!=0)return full;
        camera=true;
    }
    auto begin=field<BYTE*>(obj,0x18),end=field<BYTE*>(obj,0x20);
    auto bytes=uintptr_t(end)-uintptr_t(begin);
    if(!begin || bytes<32 || bytes>16*256 || bytes%16 || field<void*>(begin)!=input.effect)return full;
    auto output=field<BYTE*>(begin,16);
    if(!output || field<void*>(output)!=base+0x4a6390 || field<int>(output,0x1108))return full;
    bool flipX=false,flipY=false;
    for(auto p=begin+32;p!=end;p+=16){
        auto effect=field<BYTE*>(p);
        if(!effect)return full;
        if(field<BYTE>(effect,0x5a))continue;
        auto vt=field<void*>(effect);
        if(vt==base+0x4a46b8){
            flipX^=field<BYTE>(effect,0xe8)!=0;
            flipY^=field<BYTE>(effect,0xa8)!=0;
        }else if(vt==base+0x4a8278){
            for(UINT pos:{0x78u,0x1b0u,0x2e8u,0x420u,0x558u,0x690u})
                if(!plainNumber(effect+pos))return full;
        }else return full;
    }
    for(UINT pos:{0x120u,0x258u,0x390u,0x920u,0xa58u,0xb90u,0x520u,0x658u,0x790u,0xd20u,0xe58u,0xf90u})
        if(!plainNumber(output+pos))return full;
    // Reuse the host's evaluated camera, pivot and perspective for this frame.
    alignas(32) BYTE view[192]{};
    alignas(32) preview::Matrix world{},projection{};
    using Output=void*(*)(void*,void*,void*,void*);
    using MakeMatrix=void*(*)(void*,preview::Matrix*);
    reinterpret_cast<Output>(base+0x139ea0)(output,view,ctx,nullptr);
    auto release=reinterpret_cast<void(*)(void*)>(base+0x12d920);
    // In the common 2D case, accept a fully visible rectangle without
    // constructing either matrix. Only the full projection may reject it.
    if(!camera && field<float>(view,8)==0 && field<float>(view,12)==0 &&
       field<float>(view,16)==0 && field<float>(view,20)==0 &&
       field<float>(view,36)==0 && field<float>(view,40)==0 && field<float>(view,44)==0 &&
       2*std::abs(field<float>(view))+w*std::abs(field<float>(view,24))<=field<UINT>(target,8) &&
       2*std::abs(field<float>(view,4))+h*std::abs(field<float>(view,28))<=field<UINT>(target,12)){
        release(view);
        return full;
    }
    reinterpret_cast<MakeMatrix>(base+0x2923a0)(view,&world);
    reinterpret_cast<MakeMatrix>(base+0x292560)(view,&projection);
    release(view);
    return preview::visiblePart(world,projection,w,h,flipX,flipY,crop);
}
FigureBuffer** drawFigure(Figure* shape,FigureBuffer** out,void* scene,UINT w,UINT h,
                          const float* rgba,float line,BYTE rounded,UINT format){
    auto original=[&]{return drawOriginal(shape,out,scene,w,h,rgba,line,rounded,format);};
    if(_ReturnAddress()!=base+0x29b9cf || !watching || !direct || input.keepNative || !shape || !out || !rgba ||
       !w || !h || w>16384 || h>16384 || format || shape->kind==1)return original();
    auto service=*reinterpret_cast<BYTE* const*>(base+0x5c2918);
    if(!service || *reinterpret_cast<UINT*>(service+0x138)!=DXGI_FORMAT_R16G16B16A16_FLOAT)return original();
    auto dc=*reinterpret_cast<ID3D11DeviceContext**>(service+0x110);
    if(!dc)return original();
    preview::Crop crop{};
    bool camera=false;
    const preview::Crop* clip=nullptr;
#ifndef PREVIEW_UNCLIPPED
    if(gpuFigures && input.out==out){
        auto result=figureVisibility(scene,w,h,crop,camera);
        if(result==preview::Visibility::outside){
            std::lock_guard lock(figureGate);
            if(watching && direct && gpuFigures){
                ++stats.culled;
                stats.cameraCulled+=camera;
                stats.skippedPixels+=w*h;
                *out=nullptr;
                return out;
            }
        }else if(result==preview::Visibility::partial)clip=&crop;
    }
#endif
    if(!shape->path || (shape->kind==2 && (line*2>=w || line*2>=h)))return original();
    const float offset=shape->kind==3?0.5f:0.f;
    const float width=w-2*offset,height=h-2*offset;
    float scale;
    memcpy(&scale,static_cast<const BYTE*>(shape->path)+0x10,sizeof scale);
    if(gpuFigures && width>0 && height>0 && w<=preview::FigurePainter::side && h<=preview::FigurePainter::side &&
       !(scale>0 && (rounded || line*2<std::min(width*scale,height*scale)))){
        preview::ComPtr<ID2D1PathGeometry> path;
        using Path=ID2D1PathGeometry**(*)(void*,ID2D1PathGeometry**,float,float,float,float);
        reinterpret_cast<Path>(base+0x29ce30)(shape->path,&path,offset,offset,width,height);
        preview::Outline outline(w,h,rgba);
        if(path && SUCCEEDED(path->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES,nullptr,0.0625f,&outline))
           && SUCCEEDED(outline.Close())){
            std::lock_guard lock(figureGate);
            auto allocate=[&]{
                auto memory=reinterpret_cast<void*(*)(size_t)>(base+0x2eb4c4)(sizeof(FigureBuffer));
                memset(memory,0,sizeof(FigureBuffer));
                auto make=reinterpret_cast<FigureBuffer*(*)(void*,UINT,UINT,UINT)>(base+0x1f4850);
                *out=make(memory,w,h,DXGI_FORMAT_R16G16B16A16_FLOAT);
                return (*out)->texture;
            };
            const bool painted=watching && painter.paint(dc,outline.data,allocate,clip);
            // Without a texture there is nothing to hand back. Let the host draw it and handle the
            // shortage. Only the empty holder (136 bytes) is lost.
            if(painted && !(*out)->texture)*out=nullptr;
            else if(painted){
                if(clip){
                    ++stats.clipped;
                    stats.cameraClipped+=camera;
                    stats.skippedPixels+=w*h-(crop.right-crop.left)*(crop.bottom-crop.top);
                }
                ++stats.shaderDraws;
                return out;
            }
        }
    }
    auto result=original();
    std::lock_guard lock(figureGate);
    if(watching)++stats.draws;
    return result;
}
void clearProxies(void*){
    std::scoped_lock lock(gate,figureGate);
    rendering={};
    painter={};
    queue.invalidate();
    if(!watching)queue.finish();
}
double tscHz=0;
uint64_t threadCycles(){
    ULONG64 c{};
    QueryThreadCycleTime(GetCurrentThread(),&c);
    return c;
}
// Benchmark only: cycles the render thread spent computing versus the task's wall time.
// The gap is waiting, mostly for the GPU or for room in the playback buffer.
void timedRender(VideoTask* task){
    if(csv.empty())return renderOriginal(task);
    const auto start=Clock::now();
    const auto c0=threadCycles();
    renderOriginal(task);
    const auto cycles=threadCycles()-c0;
    std::lock_guard lock(gate);
    ++stats.tasks;
    stats.renderThread=GetCurrentThreadId();
    stats.taskCycles+=cycles;
    stats.taskMs+=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
void renderTask(VideoTask* task){
    if(!watching || !direct || task->kind!=3 || task->number<0 ||
       task->table!=base+0x4beb10 || !task->callback || *task->callback!=base+0x4be298 ||
       task->number<*reinterpret_cast<const int*>(task->worker+0x220))
        return renderOriginal(task);
    if(!proxyEnabled)return timedRender(task);
    const auto start=Clock::now();
    bool hit=false;
    {
        std::lock_guard lock(gate);
        ++stats.jobs;
        if(proxyEnabled && !failed && watching){
            queue.selectScene(task->scene);
            if(fitted())
                hit=queue.take(task->scene,task->number,last.box,&proxySource);
            if(!hit)rendering={task->number,queue.generation};
        }
    }
    // Never hold gate across the player callback. It acquires the playback mutex.
    if(hit){
        int number=task->number;
        using Enqueue=void(*)(void*,int*,Source*);
        reinterpret_cast<Enqueue>(const_cast<unsigned char*>(base)+0x28d700)(task->callback,&number,&proxySource);
    }else timedRender(task);
    std::lock_guard lock(gate);
    if(hit)queue.forget(&proxySource);
    rendering={};
    stats.renderMs+=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
struct RgbaView {
    UINT w{},h{},pitch{},format{};
    void* pixels{};
};
static_assert(offsetof(RgbaView,pixels)==16 && sizeof(RgbaView)==24);
RgbaView& rgbaView(void* image){
    return *reinterpret_cast<RgbaView*>(static_cast<unsigned char*>(image)+0x28);
}
bool matchesPicture(void* image,UINT w,UINT h){
    const auto& p=rgbaView(image);
    return p.w==w && p.h==h && p.pitch>=w*4 &&
        p.format==DXGI_FORMAT_R8G8B8A8_UNORM && p.pixels;
}
struct MappedPicture {
    RgbaView* view{};
    RgbaView saved{};
    preview::ComPtr<ID3D11DeviceContext> context;
    preview::ComPtr<ID3D11Texture2D> staging;
    bool open(void* image,preview::Frame& f){
        auto& p=rgbaView(image);
        if(p.pixels || p.w || p.h || p.format!=DXGI_FORMAT_R8G8B8A8_UNORM)return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(!queue.mapOriginal(f,m))return false;
        context=queue.screen;staging=queue.staging;
        // Borrow only the pixel view during the synchronous bitmap upload. Keep the host's mutex.
        view=&p;saved=p;
        p={f.w,f.h,m.RowPitch,DXGI_FORMAT_R8G8B8A8_UNORM,m.pData};
        f.key=nullptr;
        return true;
    }
    ~MappedPicture(){
        if(view){
            *view=saved;
            context->Unmap(staging.Get(),0);
        }
    }
};
// Mirror the RGBA8 destination used by the checked host build. The shader and
// viewport setup stay in AviUtl2, only its staging texture and Map are omitted.
struct alignas(16) ColorTarget {
    void* service;
    UINT w{},h{},format=DXGI_FORMAT_R8G8B8A8_UNORM,count=1,quality{},pad{};
    ID3D11Texture2D* rgba{};
    unsigned char rest[168]{};
    ~ColorTarget(){reinterpret_cast<void(*)(void*)>(const_cast<uint8_t*>(base)+0x1f2880)(this);}
};
static_assert(offsetof(ColorTarget,rgba)==0x20 && offsetof(ColorTarget,rest)==40);
std::optional<ColorTarget> color;
// Benchmark only: GPU time of the color pass and the copy or scale into the queue.
struct GpuClock {
    preview::ComPtr<ID3D11Query> q[8][3];
    preview::ComPtr<ID3D11DeviceContext> dc;
    int head=0,pending=0;
    bool open=false;
    void poll(){
        while(pending){
            auto& s=q[head];
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT f{};
            UINT64 a{},b{};
            constexpr UINT flag=D3D11_ASYNC_GETDATA_DONOTFLUSH;
            if(dc->GetData(s[0].Get(),&f,sizeof f,flag)!=S_OK || dc->GetData(s[1].Get(),&a,sizeof a,flag)!=S_OK ||
               dc->GetData(s[2].Get(),&b,sizeof b,flag)!=S_OK)return;
            if(!f.Disjoint && f.Frequency && b>=a){stats.gpuMs+=double(b-a)*1000/f.Frequency;++stats.gpuFrames;}
            head=(head+1)%8;--pending;
        }
    }
    void begin(ID3D11Device* dev,ID3D11DeviceContext* ctx){
        if(!dc){
            for(auto& s:q){
                D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
                if(FAILED(dev->CreateQuery(&d,&s[0])))return;
                d.Query=D3D11_QUERY_TIMESTAMP;
                if(FAILED(dev->CreateQuery(&d,&s[1])) || FAILED(dev->CreateQuery(&d,&s[2])))return;
            }
            dc=ctx;
        }
        poll();
        if(pending==8)return;
        auto& s=q[(head+pending)%8];
        dc->Begin(s[0].Get());dc->End(s[1].Get());
        open=true;
    }
    void end(){
        if(!open)return;
        auto& s=q[(head+pending)%8];
        dc->End(s[2].Get());dc->End(s[0].Get());
        // ReleaseSync already submitted the work; submit the closing stamp with it, not with the next frame.
        dc->Flush();
        ++pending;open=false;
    }
};
std::optional<GpuClock> gpuClock;
bool send(void* out,Source* src) {
    using namespace preview;
    if(!src->texture)return false;
    UINT w=src->w,h=src->h;
    ComPtr<ID3D11Device> device;
    src->texture->GetDevice(&device);
    ComPtr<ID3D11ShaderResourceView> original;
    D3D11_TEXTURE2D_DESC d{};
    src->texture->GetDesc(&d);
    if(d.SampleDesc.Count!=1 || d.ArraySize!=1 || d.Width!=w || d.Height!=h ||
       FAILED(device->CreateShaderResourceView(src->texture,nullptr,&original)))return false;
    const bool fits=fitted();
    if(!queue.init(device.Get(),w,h,fits?last.box:Rect{}))return false;
    auto frame=queue.claim();
    if(!frame)return false;
    stats.format=d.Format;
    if(!queue.acquire(frame))return false;
    if(!csv.empty()){
        if(!gpuClock)gpuClock.emplace();
        gpuClock->begin(device.Get(),queue.encoder.Get());
    }
    auto host=const_cast<uint8_t*>(base);
    // The color pass and queue copy share one immediate context, so the next pass can reuse the target.
    if(!color || color->service!=src->service || color->w!=w || color->h!=h){
        auto& buffer=color.emplace();
        buffer.service=src->service;
        reinterpret_cast<void(*)(void*,UINT,UINT)>(host+0x1f2a70)(&buffer,w,h);
        if(!buffer.rgba){color.reset();if(gpuClock)gpuClock->end();*frame={};return false;}
    }
    auto shader=*static_cast<unsigned char**>(out)+0xb0;
    reinterpret_cast<void(*)(void*,void*,ID3D11ShaderResourceView*,int)>(host+0x1f21f0)(shader,&*color,original.Get(),0);
    const bool pushed=queue.push(frame,out,color->rgba,true);
    if(gpuClock)gpuClock->end();
    if(!pushed)return false;
    if(proxyEnabled && fits && rendering.number>=0 && rendering.generation==queue.generation){
        int number{};
        memcpy(&number,static_cast<unsigned char*>(out)-8,sizeof number);
        if(number==rendering.number){
            frame->number=number;
            frame->generation=rendering.generation;
        }
    }
    if(fits){
        if(stats.storedW && (stats.storedW!=frame->w || stats.storedH!=frame->h))++stats.resizes;
        stats.storedW=frame->w;stats.storedH=frame->h;
        if(frame->w<w || frame->h<h)++stats.scaled;
        if(!ready)++stats.seeded;
    }
    return true;
}
uintptr_t readFrame(void* out,Source* src) {
    if(src==&proxySource){
        std::lock_guard lock(gate);
        queue.forget(out);
        if(auto f=queue.find(src)){
            f->key=out;
            // A playback served only from proxies never reaches the timed path below.
            if(!stats.requests)stats.start=Clock::now();
            ++stats.hits;++stats.sent;++stats.requests;
        }
        return 0;
    }
    if(_ReturnAddress()!=base+0x28ba35 || !src)return readOriginal(out,src);
    auto start=Clock::now();
    const auto c0=threadCycles();
    bool gpu=false;
    {
        std::scoped_lock lock(gate,figureGate);
        queue.forget(out);
        if(direct && !bench.verify && (fitted() || (!layoutKnown && preload)) && !failed){
            try{gpu=send(out,src);}catch(...){gpu=false;}
            if(gpu)sendFailures=0;
            else if(fitted() && !queue.full && persistent(sendFailures)){failed=true;failure=2;}
            if(!gpu)preload=false;
        }
    }
    uintptr_t ret=gpu?0:readOriginal(out,src);
#ifdef PREVIEW_PIXEL_CHECK
    if(bench.verify && !gpu && matchesPicture(out,src->w,src->h)){
        int number{};
        memcpy(&number,static_cast<BYTE*>(out)-8,sizeof number);
        auto& p=rgbaView(out);
        if(number>=0 && number<12){
            std::ofstream frame(csv.parent_path()/("check-"+std::to_string(int(gpuFigures.load()))+"-"+std::to_string(number)+".rgba"),std::ios::binary);
            for(UINT y=0;y<p.h;y++)frame.write(static_cast<char*>(p.pixels)+size_t(p.pitch)*y,p.w*4);
        }
    }
#endif
    double cost=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    const auto cycles=threadCycles()-c0;
    std::lock_guard lock(gate);
    stats.readCycles+=cycles;
    if(!stats.requests){
        stats.start=start;
        preload=!gpu && direct && last.zoom==0 && matchesPicture(out,src->w,src->h);
    }
    stats.requests++;
    stats.ms+=cost;
    if(gpu)++stats.sent;
    else stats.bytes+=uint64_t(src->w)*src->h*4;
    return ret;
}
uintptr_t displayFrame(void* target,void* image) {
    auto site=_ReturnAddress();
    if(site!=base+0x89d80 && site!=base+0x8fd41)return displayOriginal(target,image);
    bool queued=false,shown=false;
    MappedPicture fallback;
    {
        std::lock_guard lock(gate);
        auto next=layout(target);
        if((layoutKnown || !queue.proxies.empty()) &&
           (last.window!=next.window || last.box.w!=next.box.w || last.box.h!=next.box.h || last.zoom!=next.zoom))
            queue.invalidate();
        last=next;
        panel=target;
        layoutKnown=true;
        ready=last.valid();
        remembered=ready;
        if(auto f=queue.find(image)){
            queued=true;
            if(ready){
                auto r=preview::fit(last.box,queue.width,queue.height);
                auto area=preview::viewport(r,queue.width,queue.height,f->w,f->h);
                shown=screen.draw(queue,*f,last.window,r,area);
                if(shown && (area.w!=r.w || area.h!=r.h))++stats.centered;
            }
            if(!ready && fallback.open(image,*f)){
                ++stats.mapped;
                stats.bytes+=uint64_t(f->w)*f->h*4;
            }
            else if(!shown){
                *f={};
                // A minimized or fixed-zoom panel can't take small frames. Drop them and keep
                // the GPU path for when the panel is valid again, unless drawing itself keeps failing.
                if(ready || !bench.recover){
                    ++stats.missed;
                    if(persistent(drawFailures)){failed=true;failure=3;}
                }
                else ++stats.dropped;
            }
            else {
                drawFailures=0;
                ++stats.presented;
                const bool replay=f->replay;
                if(replay)++stats.used;
                if(proxyEnabled && queue.retain(*f,last.box) && !replay)++stats.created;
            }
        }
        // After a single missed frame keep the previous picture instead of uncovering the host's old one.
        if(!shown && screen.child && !(queued && ready && !failed))screen.hide();
    }
    uintptr_t ret=0;
    if(fallback.staging || !queued)ret=displayOriginal(target,image);
    if(watching && (!queued || shown || fallback.staging)){
        std::lock_guard lock(gate);
        stats.last=Clock::now();
        if(!stats.displayed++)stats.first=stats.last;
    }
    return ret;
}
// Benchmark only: key=value lines in PreviewBench.flag, applied when a playback starts.
void loadBench(){
    std::ifstream f(csv.parent_path()/L"PreviewBench.flag");
    std::string line;
    while(std::getline(f,line)){
        auto eq=line.find('=');
        if(eq==std::string::npos)continue;
        auto key=line.substr(0,eq);
        bool on=line.compare(eq+1,1,"1")==0;
        if(key=="direct")direct=on;
        else if(key=="proxy" && renderOriginal){proxyEnabled=on;if(!on)queue.invalidate();}
        else if(key=="seed")bench.seed=on;
        else if(key=="recover")bench.recover=on;
        else if(key=="figures"){
            if(gpuFigures.exchange(on)!=on)queue.invalidate();
        }
#ifdef PREVIEW_PIXEL_CHECK
        else if(key=="verify")bench.verify=on;
#endif
    }
}
void onState(void*) {
    bool playing=editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_PLAY;
    std::scoped_lock lock(gate,figureGate);
    if(playing && !csv.empty())loadBench();
    watching=playing;
    if(!playing && stats.requests) {
        previous=stats;
        if(!csv.empty()) {
            std::error_code e;
            bool fresh=!fs::exists(csv,e) || fs::file_size(csv,e)==0;
            std::ofstream f(csv,std::ios::app);
            if(fresh)f<<"direct,requests,scaled,displayed,fps,bytes,ms,sent,presented,missed,failure,box_x,box_y,box_w,box_h,"
                "zoom,ready,stored_w,stored_h,mapped,peak_shared,startup_ms,resizes,centered,proxy,jobs,created,hits,used,"
                "proxies,proxy_bytes,render_ms,format,seed,recover,seeded,dropped,gpu_ms,gpu_frames,"
                "tasks,task_ms,task_cpu_ms,read_cpu_ms,render_tid,figures,draws,shader_draws\n";
            f<<direct.load()<<','<<stats.requests<<','<<stats.scaled<<','<<stats.displayed<<','<<stats.fps()
             <<','<<stats.bytes<<','<<stats.ms<<','<<stats.sent<<','<<stats.presented<<','<<stats.missed<<','<<failure
             <<','<<last.box.x<<','<<last.box.y<<','<<last.box.w<<','<<last.box.h<<','<<last.zoom<<','<<ready
             <<','<<stats.storedW<<','<<stats.storedH<<','<<stats.mapped<<','<<queue.peakBytes<<','<<stats.startupMs()
             <<','<<stats.resizes<<','<<stats.centered<<','<<proxyEnabled.load()<<','<<stats.jobs
             <<','<<stats.created<<','<<stats.hits<<','<<stats.used<<','<<queue.proxies.size()
             <<','<<queue.proxyBytes<<','<<stats.renderMs<<','<<stats.format<<','<<bench.seed
             <<','<<bench.recover<<','<<stats.seeded<<','<<stats.dropped<<','<<stats.gpuMs<<','<<stats.gpuFrames
             <<','<<stats.tasks<<','<<stats.taskMs<<','<<(tscHz?stats.taskCycles*1000/tscHz:0)
             <<','<<(tscHz?stats.readCycles*1000/tscHz:0)<<','<<stats.renderThread
             <<','<<gpuFigures.load()<<','<<stats.draws<<','<<stats.shaderDraws<<'\n';
            auto path=csv.parent_path()/"visibility064.csv";
            bool first=!fs::exists(path,e) || fs::file_size(path,e)==0;
            std::ofstream v(path,std::ios::app);
            if(first)v<<"culled,clipped,camera_culled,camera_clipped,skipped_pixels\n";
            v<<stats.culled<<','<<stats.clipped<<','<<stats.cameraCulled<<','
             <<stats.cameraClipped<<','<<stats.skippedPixels<<'\n';
        }
    }
    if(!playing){
        painter={};
        if(failed || !direct || !proxyEnabled)queue.invalidate();
        gpuClock.reset();
        screen.close();color.reset();queue.finish();rendering={};ready=failed=layoutKnown=preload=false;failure=sendFailures=drawFailures=0;stats={};
    }
}
bool install() try {
    wchar_t file[32768]{};
    auto n=GetModuleFileNameW(nullptr,file,32768);
    if(!n || n>=32768)return false;
    std::ifstream stream(file,std::ios::binary|std::ios::ate);
    if(stream.tellg()!=6291456)return false;
    std::vector<uint8_t> bytes(6291456);
    stream.seekg(0);
    if(!stream.read(reinterpret_cast<char*>(bytes.data()),bytes.size()) ||
       !avihook::compat::digestMatches(bytes.data(),6291456,"241655D93E232AF882DE2AEFB640A2E5553E31ECA287A2748622D4AAF96E8C66"))return false;
    auto disk=nsb::Image::fromFile(file);
    if(!disk)return false;
    for(auto r:{0x28ba30,0x1f0c40,0x830e0,0x1f2a70,0x1f21f0,0x1f2880,0x89d7b,0x8fd3c})
        if(memcmp(disk->at(r),base+r,32))return false;
    auto folder=fs::path(file).parent_path();
    if(fs::is_regular_file(folder/L"PreviewBench.flag")){
        csv=folder/L"bench.csv";
        // Thread cycle counts tick at the TSC rate; calibrate it once against the performance counter.
        LARGE_INTEGER f{},a{},b{};
        QueryPerformanceFrequency(&f);QueryPerformanceCounter(&a);
        auto r0=__rdtsc();
        Sleep(50);
        auto r1=__rdtsc();
        QueryPerformanceCounter(&b);
        tscHz=double(r1-r0)*f.QuadPart/double(b.QuadPart-a.QuadPart);
    }
    auto g=std::make_unique<avihook::Group>();
    g->add("48 89 5C 24 18 55 56 57 48 83 EC 50 48 8B 05 3D B4 37 00 48 33 C4 48 89 44 24 48",readFrame,readOriginal);
    g->add("48 89 5C 24 18 55 56 57 48 81 EC 90 00 00 00 48 8B 05 9A 8F 4E 00",displayFrame,displayOriginal);
    // The hook is installed whenever the host matches; proxyEnabled only switches its use.
    bool proxyUsable=true;
    for(auto r:{0x29a590,0x29a69e,0x28d700,0x28b870,0x28b9bd})
        if(memcmp(disk->at(r),base+r,32))proxyUsable=false;
    if(*reinterpret_cast<const uint8_t* const*>(base+0x4be2a8)!=base+0x28d700 ||
       *reinterpret_cast<const uint8_t* const*>(base+0x4beb20)!=base+0x29a590)proxyUsable=false;
    if(proxyUsable)
        g->add("48 89 5C 24 10 57 48 81 EC C0 00 00 00 48 8B 05 EC 1A 2D 00 48 33 C4 48 89 84 24 B0 00 00 00 48 8B D9 8B 49",renderTask,renderOriginal);
    bool compatible=true;
    for(auto r:{0x29ce30,0x29b930,0x29bad0,0x29b9ca,0x29bba5,0x29bbe2,0x29bf1a,0x29c024,0x1f4850,0x2eb4c4})
        if(memcmp(disk->at(r),base+r,32))compatible=false;
    if(compatible)
        g->add("48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 68 88 48 81 EC 38 01 00 00 C5 F8 29 70 A8 C5 F8 29 78 98 C5 78 29 40 88 C5 78 29 88 78 FF FF FF C5 78 29 90 68",drawFigure,drawOriginal);
    for(auto r:{0x1b7630,0x294b55,0x1b77eb,0x139ea0,0x2923a0,0x292560,0x12d920,0x1c1690,0x139d90,0x136ca0,0x12f8e0})
        if(memcmp(disk->at(r),base+r,32))compatible=false;
    if(compatible)
        g->add("48 8B C4 48 89 70 18 48 89 78 20 41 56 48 81 EC 90 00 00 00 48 8B FA C5 F8 29 70 E8 48 8B F1 C5 F8 29 78 D8",loadFigure,loadOriginal);
    g->enable();
    hooks=g.release();
    return true;
} catch(...){return false;}
void displayMode(HWND w,HINSTANCE){
    if(!hooks || editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT){
        MessageBoxW(w,L"対象外のバージョンか、再生・出力中です。",L"PreviewDirect",MB_OK);return;
    }
    Counts c;
    {std::lock_guard lock(gate);c=previous;}
    wchar_t text[512]{},dimensions[64]=L"対象なし";
    if(c.storedW)swprintf_s(dimensions,L"%u × %u",c.storedW,c.storedH);
    swprintf_s(text,L"現在の映像表示　%s\n前回の再生　%.2f fps\n最後の先読みサイズ　%s\nDirect3D 11 で表示　%llu / %llu 枚\nCPU への読み戻し　%llu 枚\n表示失敗　%llu 枚\n\n自動倍率では映像と先読み画像を表示欄に合わせます。\nDirect3D 11 を使いますか？\n「いいえ」で標準表示に戻ります。",
        direct?L"Direct3D 11":L"標準",c.fps(),dimensions,c.presented,c.displayed,c.requests-c.sent+c.mapped,c.missed);
    int choice=MessageBoxW(w,text,L"PreviewDirect",MB_YESNOCANCEL|MB_ICONQUESTION|(direct?MB_DEFBUTTON1:MB_DEFBUTTON2));
    if(choice==IDYES||choice==IDNO){
        direct=choice==IDYES;
        if(!direct)clearProxies(nullptr);
    }
}
void figureMode(HWND w,HINSTANCE){
    if(!hooks || !drawOriginal || editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT){
        MessageBoxW(w,L"対象外のバージョンか、再生・出力中です。",L"PreviewDirect",MB_OK);return;
    }
    Counts c;
    {std::lock_guard lock(gate);c=previous;}
    wchar_t text[512]{};
    swprintf_s(text,L"図形の GPU 描画　%s\n前回の対象図形　シェーダー %u 回　Direct2D %u 回\n画面外でスキップ %u 回　部分描画 %u 回\nうちカメラ制御あり　スキップ %u 回　部分描画 %u 回\n\n映像表示で Direct3D 11 を選んでください。\n再生中は画面内に映る範囲を判定できる図形だけ描画範囲を絞ります。\n輪郭の色や滑らかさが標準描画と異なることがあります。\n停止中の編集画面と書き出しには適用しません。\n\n図形の GPU 描画を使いますか？",
        gpuFigures?L"有効":L"無効",c.shaderDraws,c.draws,c.culled,c.clipped,c.cameraCulled,c.cameraClipped);
    int choice=MessageBoxW(w,text,L"PreviewDirect",MB_YESNOCANCEL|MB_ICONQUESTION|(gpuFigures?MB_DEFBUTTON1:MB_DEFBUTTON2));
    if((choice==IDYES || choice==IDNO) && gpuFigures.exchange(choice==IDYES)!=(choice==IDYES))
        clearProxies(nullptr);
}
void proxyMode(HWND w,HINSTANCE){
    if(!hooks || !renderOriginal || editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT){
        MessageBoxW(w,L"対象外のバージョンか、再生・出力中です。",L"PreviewDirect",MB_OK);return;
    }
    Counts c;
    size_t count,bytes;
    {
        std::lock_guard lock(gate);
        c=previous;count=queue.proxies.size();bytes=queue.proxyBytes;
    }
    wchar_t msg[600]{};
    swprintf_s(msg,L"プロキシ編集　%s\nGPU に保持中　%zu 枚　%.1f MiB\n前回の再生　新規 %u 枚　再利用 %u 枚\n\n自動倍率と Direct3D 11 が必要です。初回の再生で表示サイズの画像を作り、同じ区間の再生で描画を省きます。\n毎回変化するスクリプトや外部で更新した素材の確認には無効にしてください。\n\nプロキシ編集を使いますか？\n「いいえ」で無効にし、保持した画像を破棄します。",
        proxyEnabled?L"有効":L"無効",count,bytes/1048576.,c.created,c.used);
    int choice=MessageBoxW(w,msg,L"PreviewDirect",MB_YESNOCANCEL|MB_ICONQUESTION|(proxyEnabled?MB_DEFBUTTON1:MB_DEFBUTTON2));
    if(choice==IDYES||choice==IDNO){
        proxyEnabled=choice==IDYES;
        if(!proxyEnabled)clearProxies(nullptr);
    }
}
}
EXTERN_C __declspec(dllexport) DWORD RequiredVersion(){return 2012200;}
EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(){
    static COMMON_PLUGIN_TABLE info{L"PreviewDirect",L"PreviewDirect 0.6.5 図形の GPU 描画"};
    return &info;
}
EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host){
    editor=host->create_edit_handle();
    if(editor && install())host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_STATE,nullptr,onState);
    host->register_config_menu(L"PreviewDirect 映像表示",displayMode);
    host->register_config_menu(L"PreviewDirect 図形の GPU 描画",figureMode);
    if(hooks && (renderOriginal || drawOriginal)){
        host->register_event_listener(EVENT_TYPE::UPDATE_OBJECT,nullptr,clearProxies);
        host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_SCENE,nullptr,clearProxies);
        host->register_project_load_handler([](PROJECT_FILE*){clearProxies(nullptr);});
        host->register_clear_cache_handler([](EDIT_SECTION*){clearProxies(nullptr);});
    }
    host->register_config_menu(L"PreviewDirect プロキシ編集",proxyMode);
}
EXTERN_C __declspec(dllexport) void UninitializePlugin(){
    if(hooks && hooks->close()){delete hooks;hooks=nullptr;}
    if(hooks){
        HMODULE pin{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&readFrame),&pin);
    } else {gpuClock.reset();screen.close();color.reset();queue={};painter={};}
}
