#include "present.h"
#include "figures.h"
#include "text.h"
#include "tags.h"
#include "models.h"
#include "scripts.h"
#include "shaders.h"
#include "host.h"
#include "plugin2.h"
#include "settings.h"
#include "log.h"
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
namespace nsb { // built in from ../NestedSceneBoost
std::wstring install();
void logFallbacks();
const wchar_t* cacheIniPath();
std::optional<uint64_t> cacheLimitBytes(const wchar_t* ini,bool useEnvironment);
bool saveCacheLimit(std::optional<unsigned> mib);
}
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
    if(_ReturnAddress()==host::at<0x294b6e>() && ctx){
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
    return vt==host::at<0x4a3a00>() || vt==host::at<0x4a3a70>() || vt==host::at<0x4a45d8>();
}
preview::Visibility figureVisibility(void* scene,UINT w,UINT h,preview::Crop& crop,bool& camera){
    constexpr auto full=preview::Visibility::full;
    auto ctx=input.ctx;
    if(!ctx || field<void*>(ctx)!=scene || !input.effect || field<void*>(input.effect)!=host::at<0x4a9f68>())return full;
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
        if(!effect || field<void*>(effect)!=host::at<0x4a5e08>() || field<float>(effect,0x17a0)!=0)return full;
        camera=true;
    }
    auto begin=field<BYTE*>(obj,0x18),end=field<BYTE*>(obj,0x20);
    auto bytes=uintptr_t(end)-uintptr_t(begin);
    if(!begin || bytes<32 || bytes>16*256 || bytes%16 || field<void*>(begin)!=input.effect)return full;
    auto output=field<BYTE*>(begin,16);
    if(!output || field<void*>(output)!=host::at<0x4a6390>() || field<int>(output,0x1108))return full;
    bool flipX=false,flipY=false;
    for(auto p=begin+32;p!=end;p+=16){
        auto effect=field<BYTE*>(p);
        if(!effect)return full;
        if(field<BYTE>(effect,0x5a))continue;
        auto vt=field<void*>(effect);
        if(vt==host::at<0x4a46b8>()){
            flipX^=field<BYTE>(effect,0xe8)!=0;
            flipY^=field<BYTE>(effect,0xa8)!=0;
        }else if(vt==host::at<0x4a8278>()){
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
    reinterpret_cast<Output>(host::at<0x139ea0>())(output,view,ctx,nullptr);
    auto release=reinterpret_cast<void(*)(void*)>(host::at<0x12d920>());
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
    reinterpret_cast<MakeMatrix>(host::at<0x2923a0>())(view,&world);
    reinterpret_cast<MakeMatrix>(host::at<0x292560>())(view,&projection);
    release(view);
    return preview::visiblePart(world,projection,w,h,flipX,flipY,crop);
}
FigureBuffer** drawFigure(Figure* shape,FigureBuffer** out,void* scene,UINT w,UINT h,
                          const float* rgba,float line,BYTE rounded,UINT format){
    auto original=[&]{return drawOriginal(shape,out,scene,w,h,rgba,line,rounded,format);};
    if(_ReturnAddress()!=host::at<0x29b9cf>() || !watching || !direct || input.keepNative || !shape || !out || !rgba ||
       !w || !h || w>16384 || h>16384 || format || shape->kind==1)return original();
    auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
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
    // The host draws a line around a path that is smaller by its width.
    const bool stroked=scale>0 && line*2<std::min(width*scale,height*scale);
    if(gpuFigures && width>0 && height>0 && w<=preview::FigurePainter::side && h<=preview::FigurePainter::side &&
       !(scale>0 && rounded) && (!stroked || gpuStrokes)){
        preview::ComPtr<ID2D1PathGeometry> path;
        using Path=ID2D1PathGeometry**(*)(void*,ID2D1PathGeometry**,float,float,float,float);
        const float less=stroked?line/scale:0,from=less*.5f+offset;
        reinterpret_cast<Path>(host::at<0x29ce30>())(shape->path,&path,from,from,width-less,height-less);
        preview::Outline outline(w,h,rgba);
        preview::Stroke stroke;
        ID2D1SimplifiedGeometrySink* sink=&outline;
        if(stroked)sink=&stroke;
        if(path && SUCCEEDED(path->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES,nullptr,0.0625f,sink))
           && (stroked?stroke.sides(line*.5f,outline):SUCCEEDED(outline.Close()))){
            std::lock_guard lock(figureGate);
            auto allocate=[&]{
                *out=newBuffer(w,h,DXGI_FORMAT_R16G16B16A16_FLOAT);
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
// The host widens every glyph outline with Direct2D on the CPU and opens and flushes a target per text
// object. While a text is laid out here its outlines go to TextPainter instead. Direct2D opens on the same
// picture only if something else comes up (emoji, images, strikethrough, a sharp outline) and draws the rest.
struct Canvas { ID2D1Bitmap1* bitmap; ID2D1DeviceContext* dc; };
struct TextPass;
thread_local TextPass* textPass{};
void watchOutlines(ID2D1Factory* factory);
struct TextPass {
    FigureBuffer* out;
    Canvas canvas{};
    preview::ComPtr<ID2D1Multithread> guard;
    std::unique_lock<std::mutex> lock{figureGate,std::defer_lock};
    bool native=false;
    explicit TextPass(FigureBuffer* target):out(target){
        canvas.dc=field<ID2D1DeviceContext*>(field<void*>(host::at<0x5c2918>()),0x120);
        const auto factory=field<ID2D1Factory*>(field<void*>(host::at<0x5c2808>()),0x158);
        factory->QueryInterface(IID_PPV_ARGS(&guard));
        // Direct2D's lock first: the UI thread can hold it, but never asks for it under figureGate.
        guard->Enter();
        lock.lock();
        watchOutlines(factory);
        if(watching && textPainter.begin(out->texture))textPass=this;
    }
    void open(){
        if(native)return;
        textPainter.flush();
        reinterpret_cast<Canvas*(*)(Canvas*,FigureBuffer*)>(host::at<0x1ebc40>())(&canvas,out);
        canvas.dc->SetTarget(canvas.bitmap);
        canvas.dc->BeginDraw();
        native=true;
    }
    // Also runs if the host throws, like its own cleanup.
    ~TextPass(){
        textPass=nullptr;
        if(native)canvas.dc->EndDraw();
        else textPainter.flush();
        if(canvas.bitmap){canvas.dc->SetTarget(nullptr);canvas.bitmap->Release();}
        guard->Leave();
    }
};
using RenderText=void(*)(BYTE*,FigureBuffer*);
RenderText textOriginal{};
void renderText(BYTE* text,FigureBuffer* out){
    const auto site=_ReturnAddress();
    // All three callers have just cleared the picture: a text, one split into characters and a script.
    if((site!=host::at<0x1bbb07>() && site!=host::at<0x1bca06>() && site!=host::at<0x27a359>()) || !gpuTexts || !watching || !direct ||
       !out->texture || !field<int>(text,0x1bc))return textOriginal(text,out);
    {
        TextPass pass(out);
        if(textPass){
            reinterpret_cast<void(*)(BYTE*,Canvas*)>(host::at<0x1f8100>())(text,&pass.canvas);
            ++stats.texts;
            stats.mixedTexts+=pass.native;
            return;
        }
    }
    textOriginal(text,out);
}
D2D1_COLOR_F brushColor(ID2D1Brush* brush){
    if(!brush)return {};
    auto c=static_cast<ID2D1SolidColorBrush*>(brush)->GetColor(); // the host makes no other kind for text
    c.a*=brush->GetOpacity();
    return c;
}
// The host asks Direct2D for an empty geometry per glyph, lets DirectWrite fill it, draws it and drops it.
// Hand it ours at that one call instead.
preview::GlyphOutline glyphOutline; // under figureGate, like the painter
std::atomic<bool> directOutlines{true};
bool knownOutlineCall=false;
using CreatePath=HRESULT(STDMETHODCALLTYPE*)(ID2D1Factory*,ID2D1PathGeometry**);
CreatePath createPathOriginal{};
HRESULT STDMETHODCALLTYPE createPath(ID2D1Factory* factory,ID2D1PathGeometry** out){
    if(_ReturnAddress()!=host::at<0x1f8da6>() || !textPass || textPass->native || !directOutlines)return createPathOriginal(factory,out);
    *out=&glyphOutline;
    return S_OK;
}
void watchOutlines(ID2D1Factory* factory){
    if(createPathOriginal || !knownOutlineCall)return;
    auto slot=*reinterpret_cast<CreatePath**>(factory)+10; // ID2D1Factory::CreatePathGeometry
    DWORD old{};
    if(!VirtualProtect(slot,sizeof *slot,PAGE_READWRITE,&old))return;
    createPathOriginal=*slot;
    InterlockedExchangePointer(reinterpret_cast<void**>(slot),reinterpret_cast<void*>(createPath));
    VirtualProtect(slot,sizeof *slot,old,&old);
}
using DrawOutline=void(*)(Canvas*,ID2D1Geometry*,ID2D1Brush*,float,float,ID2D1Brush*,float,ID2D1StrokeStyle*,const D2D1_MATRIX_3X2_F*);
DrawOutline outlineOriginal{};
void drawOutline(Canvas* canvas,ID2D1Geometry* shape,ID2D1Brush* fill,float x,float y,
                 ID2D1Brush* line,float width,ID2D1StrokeStyle* style,const D2D1_MATRIX_3X2_F* transform){
    const bool ours=shape==&glyphOutline;
    if(textPass && !textPass->native){
        if(!(width>0))line=nullptr;
        D2D1_MATRIX_3X2_F m{1,0,0,1,0,0};
        if(transform)m=*transform;
        m._31+=x;m._32+=y;
        preview::ComPtr<ID2D1PathGeometry> path;
        const bool round=!line || (style && style->GetLineJoin()==D2D1_LINE_JOIN_ROUND && style->GetDashStyle()==D2D1_DASH_STYLE_SOLID);
        if(round && (ours?textPainter.draw(glyphOutline,m,brushColor(fill),brushColor(line),line?width:0):
                     SUCCEEDED(shape->QueryInterface(IID_PPV_ARGS(&path))) &&
                     textPainter.draw(path.Get(),m,brushColor(fill),brushColor(line),line?width:0)))return;
        textPass->open();
    }
    preview::ComPtr<ID2D1PathGeometry> real;
    if(ours){
        if(FAILED(createPathOriginal(field<ID2D1Factory*>(field<void*>(host::at<0x5c2808>()),0x158),&real)) || !glyphOutline.copyTo(real.Get()))return;
        shape=real.Get();
    }
    outlineOriginal(canvas,shape,fill,x,y,line,width,style,transform);
}
using ColorGlyph=bool(*)(BYTE*,float,float);
ColorGlyph colorOriginal{};
bool colorGlyph(BYTE* text,float x,float y){
    if(textPass && !textPass->native){
        auto font=reinterpret_cast<IUnknown*(*)(BYTE*)>(host::at<0x1feee0>())(text+(field<void*>(text,0x118)?0x118:0x58));
        preview::ComPtr<IDWriteFontFace2> face;
        if(SUCCEEDED(font->QueryInterface(IID_PPV_ARGS(&face))) && !face->IsColorFont())return false;
        textPass->open();
    }
    return colorOriginal(text,x,y);
}
using TextImage=void(*)(BYTE*,float,float);
TextImage imageOriginal{};
void textImage(BYTE* text,float x,float y){
    if(textPass && field<void*>(text,0x3a0))textPass->open();
    imageOriginal(text,x,y);
}
using StrikeLine=void(*)(BYTE*);
StrikeLine strikeOriginal{};
void strikeLine(BYTE* text){
    if(textPass && field<BYTE>(text,0x410))textPass->open();
    strikeOriginal(text);
}
// The host compiles a std::wregex for every control code such as <s60>, twice per text and frame, and throws
// it away. What it compiles from a constant never changes, so compile each pattern once and hand out what
// copying a std::wregex gives: the same nodes and locale with one more reference. Matching stays the host's.
struct Regex { BYTE* root; void* collate; void* ctype; void* reserved; void** locale; };
static_assert(sizeof(Regex)==0x28);
using BuildRegex=Regex*(*)(Regex*,const wchar_t*);
BuildRegex regexOriginal{};
std::atomic<bool> sharedPatterns{true},ownTags{true};
std::span<const uint8_t> rdata;
std::mutex tagLock;
std::unordered_map<const void*,preview::TagPattern> tagPatterns; // by the root of the compiled pattern
Regex* buildRegex(Regex* out,const wchar_t* pattern){
    const auto at=reinterpret_cast<const uint8_t*>(pattern);
    if(!sharedPatterns || at<rdata.data() || at>=rdata.data()+rdata.size())return regexOriginal(out,pattern); // .rdata only
    static std::mutex lock;
    static std::unordered_map<const wchar_t*,Regex> compiled; // about 30 patterns, kept until the host exits
    std::lock_guard hold(lock);
    auto found=compiled.find(pattern);
    if(found==compiled.end()){
        Regex made{};
        regexOriginal(&made,pattern);
        preview::TagPattern tag;
        if(tag.load(pattern)){
            std::lock_guard tags(tagLock);
            tagPatterns.emplace(made.root,std::move(tag));
        }
        found=compiled.emplace(pattern,made).first;
    }
    *out=found->second;
    _InterlockedIncrement(reinterpret_cast<long*>(out->root+0x2c));
    static_cast<void(***)(void*)>(static_cast<void*>(out->locale))[0][1](out->locale); // _Incref
    return out;
}
// std::regex_search on those patterns costs the host more than the rest of a control code. Fill in the same
// std::wcmatch ourselves when the pattern is a simple one and matches right where the search starts.
struct SubMatch { const wchar_t* first; const wchar_t* second; uint64_t matched; };
struct MatchResults { const wchar_t* start; uint64_t ready; SubMatch* first; SubMatch* last; SubMatch* end; SubMatch prefix,suffix,null; };
static_assert(sizeof(MatchResults)==sizeof(std::wcmatch) && sizeof(SubMatch)==sizeof(std::wcsub_match));
using SearchTag=uint64_t(*)(const wchar_t*,const wchar_t*,MatchResults*,const Regex*,UINT,const wchar_t*);
SearchTag searchOriginal{};
uint64_t searchTag(const wchar_t* first,const wchar_t* stop,MatchResults* out,const Regex* regex,UINT flags,const wchar_t* before){
    if(ownTags && out && !out->first && !flags && first==before){
        const preview::TagPattern* tag{};
        {
            std::lock_guard hold(tagLock);
            if(const auto found=tagPatterns.find(regex->root);found!=tagPatterns.end())tag=&found->second;
        }
        preview::TagPattern::Range m[preview::TagPattern::groupLimit];
        // std::wregex gives up on very long texts. Leave those to it.
        if(tag && tag->match(first,stop,m) && m[0].last-first<200){
            const auto all=static_cast<SubMatch*>(hostAlloc(tag->groups*sizeof(SubMatch)));
            for(int i=0;i<tag->groups;i++)all[i]=m[i].first?SubMatch{m[i].first,m[i].last,1}:SubMatch{stop,stop,0};
            const auto end=m[0].last;
            *out={first,1,all,all+tag->groups,all+tag->groups,{first,first,0},{end,stop,end!=stop},{stop,stop,0}};
            return 1;
        }
    }
    return searchOriginal(first,stop,out,regex,flags,before);
}
// The host asks for a movie's picture only when it is about to draw it, so every frame waits for the decoder.
// While a movie plays steadily, let the host's own request run once more for the next frame. It works out the
// position and speed itself, so nothing is guessed.
using PreloadMovie=uint64_t(*)(BYTE*,BYTE*,uint64_t,uint64_t);
PreloadMovie preloadOriginal{};
std::atomic<bool> readAhead{true};
struct {
    std::mutex lock;
    std::unordered_map<BYTE*,int> shown; // the frame each movie was last asked for
    uint64_t rendering=0,bytes=0;        // the frame being rendered and what its movies take at most
} movies;
uint64_t preloadMovie(BYTE* movie,BYTE* context,uint64_t c,uint64_t d){
    const auto result=preloadOriginal(movie,context,c,d);
    if(!watching || !readAhead)return result;
    const auto object=field<BYTE*>(context,0x40);
    const int frame=field<int>(context,0xc);
    const UINT size=reinterpret_cast<UINT(*)(BYTE*)>(host::at<0x1b9930>())(movie);
    {
        std::lock_guard hold(movies.lock);
        if(movies.rendering!=field<uint64_t>(context,0x30)){movies.rendering=field<uint64_t>(context,0x30);movies.bytes=0;}
        movies.bytes+=uint64_t(size&0xffff)*(size>>16)*8;
        const auto run=movies.shown.try_emplace(movie,frame).first;
        // Skipped frames and a changing speed end the run, so a wrong step costs one extra read at most.
        const bool steady=run->second==frame-1;
        run->second=frame;
        // Two frames of every movie have to stay in the host's picture cache with room for other pictures.
        const uint64_t room=uint64_t(field<UINT>(field<BYTE*>(movie,0xc0),0x228))<<20;
        if(!steady || !object || frame>=field<int>(object,0x54) || movies.bytes*3>room)return result;
    }
    BYTE section[0x20];
    memcpy(section,context+0x50,sizeof section);
    const double time=field<double>(context,0x10);
    const auto place=[&](int f,double t){memcpy(context+0xc,&f,sizeof f);memcpy(context+0x10,&t,sizeof t);};
    place(frame+1,time+1);
    reinterpret_cast<void(*)(BYTE*,BYTE*,int,double)>(host::at<0x2913b0>())(context+0x50,object,frame+1,time+1);
    preloadOriginal(movie,context,c,d);
    place(frame,time);
    memcpy(context+0x50,section,sizeof section);
    return result;
}
// An input plugin writes every picture of every movie into one buffer, and the host copies it from there to memory of
// its own. Where the rows are the same, let the two trade their memory instead.
std::atomic<bool> tradeReads{true};
struct Memory { void* data; UINT capacity,used; };
// When a movie has no picture to give, its plugin leaves the buffer as it is and the host shows the picture read
// before. The traded memory holds an older one, so mark it, and bring that picture back if the marks are still there.
struct LastRead {
    std::mutex lock;
    std::shared_ptr<void> picture;
    static constexpr BYTE mark[16]{0x50,0x44,0xa7,0x1e,0x93,0x5b,0xc8,0x02,0xf1,0x6d,0x3a,0xb4,0x0f,0xe9,0x76,0x85};
    static std::array<size_t,3> places(size_t bytes){return {0,bytes/2&~size_t(15),bytes-sizeof mark};}
    static void set(void* data,size_t bytes){for(auto at:places(bytes))memcpy(static_cast<BYTE*>(data)+at,mark,sizeof mark);}
    static bool untouched(const void* data,size_t bytes){
        const auto all=places(bytes);
        return std::all_of(all.begin(),all.end(),[&](size_t at){return !memcmp(static_cast<const BYTE*>(data)+at,mark,sizeof mark);});
    }
} lastRead;
using ConvertPicture=void(*)(BYTE*,BYTE*,void*);
ConvertPicture convertOriginal{};
void convertPicture(BYTE* picture,BYTE* header,void* data){
    if(_ReturnAddress()!=host::at<0x24b74c>() || !tradeReads)return convertOriginal(picture,header,data);
    auto& read=*reinterpret_cast<Memory*>(header-0x10);
    auto& own=*reinterpret_cast<Memory*>(picture+0x10);
    const UINT height=field<UINT>(picture,4),stride=field<UINT>(picture,8),format=field<UINT>(picture,0xc);
    const UINT width=field<UINT>(header,4),bits=field<USHORT>(header,0xe);
    const UINT row=bits==16 && format==DXGI_FORMAT_YUY2?(width*2+3)&~3u:
        bits==64 && (format==DXGI_FORMAT_R16G16B16A16_FLOAT || format==DXGI_FORMAT_R16G16B16A16_UNORM)?width*8:0;
    const size_t bytes=size_t(row)*height;
    std::lock_guard hold(lastRead.lock);
    if(lastRead.picture && data==read.data && LastRead::untouched(data,read.used)){
        const auto& before=*reinterpret_cast<const Memory*>(static_cast<BYTE*>(lastRead.picture.get())+0x10);
        memcpy(data,before.data,std::min(before.used,read.used));
    }
    if(!row || row!=stride || data!=read.data || !own.data || bytes<64 || bytes>std::min(read.capacity,own.capacity))
        return convertOriginal(picture,header,data);
    std::swap(read.data,own.data);
    std::swap(read.capacity,own.capacity);
    LastRead::set(read.data,read.used);
    // The host made the picture with make_shared, so its counts are just before it.
    struct { void* picture; void* counts; } shared{picture,picture-0x10};
    lastRead.picture=reinterpret_cast<const std::shared_ptr<void>&>(shared);
}
// Every decoded picture gets memory of its own. Blocks this big come straight from Windows, which has to
// clear and map each page again. While playing, keep a few freed blocks and hand them out at the same size.
using AlignedAlloc=void*(*)(size_t,size_t);
using AlignedFree=void(*)(void*);
AlignedAlloc allocOriginal{};
AlignedFree freeOriginal{};
std::atomic<bool> reuseBlocks{true};
struct Blocks {
    static constexpr size_t least=1<<20,most=128<<20;
    std::mutex lock;
    std::unordered_map<void*,size_t> sizes;     // every live big block
    std::vector<std::pair<size_t,void*>> spare; // oldest first
    size_t held=0;
    void clear(size_t limit=0){
        while(held>limit){held-=spare.front().first;freeOriginal(spare.front().second);spare.erase(spare.begin());}
    }
} blocks;
void* alignedAlloc(size_t size,size_t align){
    if(size<blocks.least || align!=32)return allocOriginal(size,align);
    std::unique_lock hold(blocks.lock);
    void* p{};
    const auto found=std::find_if(blocks.spare.begin(),blocks.spare.end(),[&](auto& b){return b.first==size;});
    if(found!=blocks.spare.end()){p=found->second;blocks.held-=size;blocks.spare.erase(found);}
    else{hold.unlock();p=allocOriginal(size,align);hold.lock();}
    if(p)blocks.sizes[p]=size;
    return p;
}
void alignedFree(void* p){
    if(p){
        std::lock_guard hold(blocks.lock);
        if(const auto found=blocks.sizes.find(p);found!=blocks.sizes.end()){
            const auto size=found->second;
            blocks.sizes.erase(found);
            if(watching && reuseBlocks && size<=blocks.most){
                blocks.spare.push_back({size,p});blocks.held+=size;
                blocks.clear(blocks.most);
                return;
            }
        }
    }
    freeOriginal(p);
}
// The host stops keeping still pictures on the GPU once a frame uses 256 MB of them, but it counts a picture
// again each time it is used. Count every file once per frame. The host starts a frame at zero.
using LoadStill=void(*)(BYTE*,void*,const std::wstring*,double);
LoadStill stillOriginal{};
std::atomic<bool> countOnce{true};
void loadStill(BYTE* cache,void* out,const std::wstring* path,double d){
    static std::unordered_set<std::wstring> seen; // only the render thread loads stills
    const auto before=field<int64_t>(cache,0x110);
    stillOriginal(cache,out,path,d);
    if(!countOnce)return;
    if(!before)seen.clear();
    if(field<int64_t>(cache,0x110)<=before)return;
    if(!seen.insert(*path).second)memcpy(cache+0x110,&before,sizeof before);
}
// The host prepares the vertices of a model file again for every draw. See models.h.
preview::Models models;
std::atomic<bool> keepModels{true},modelsRight{true};
size_t materialSize=0; // it grew by 8 bytes in 2.1.22
thread_local std::weak_ptr<void> loadedModel;
struct ModelDraw { std::shared_ptr<preview::Model> model; size_t at=0; };
thread_local ModelDraw* modelDraw=nullptr;
using GetModel=void(*)(void*,std::shared_ptr<void>*,void*,void*);
GetModel getModelOriginal{};
void getModel(void* cache,std::shared_ptr<void>* out,void* key,void* loader){
    const bool drawing=_ReturnAddress()==host::at<0x1624d9>();
    getModelOriginal(cache,out,key,loader);
    if(drawing)loadedModel=*out;
}
using DrawModel=void(*)(const void*,void*);
DrawModel drawModelOriginal{};
void drawModel(const void* model,void* context){
    const auto source=std::exchange(loadedModel,{}).lock();
    ModelDraw draw;
    if(keepModels && source && source.get()==model)draw.model=models.get(source,materialSize);
    struct Restore { ModelDraw* prev; ~Restore(){modelDraw=prev;} } restore{modelDraw};
    modelDraw=draw.model?&draw:nullptr;
    drawModelOriginal(draw.model?draw.model->standIn:model,context);
}
// Every picture and shape is drawn through here, a model once for each material.
using Output=void(*)(BYTE*,void*,void*);
Output outputOriginal{};
void output(BYTE* context,void* target,void* picture){
    const auto draw=modelDraw;
    if(!draw)return outputOriginal(context,target,picture);
    struct Restore { ModelDraw* prev; ~Restore(){modelDraw=prev;} } restore{draw};
    modelDraw=nullptr;
    auto& shape=*reinterpret_cast<std::shared_ptr<void>*>(context+0x118);
    draw->model->skipEmpty(draw->at);
    bool right=true;
    auto whole=draw->model->list(draw->at,shape.get(),picture!=nullptr,
        hostContext,right);
    draw->at+=materialSize;
    if(!right)keepModels=modelsRight=false;
    if(!whole)return outputOriginal(context,target,picture);
    whole.swap(shape);
    outputOriginal(context,target,picture);
    whole.swap(shape);
}
// The pixel check fills what a partial copy leaves out, so that a read from there shows.
void markUnset([[maybe_unused]] FigureBuffer* b){
#ifdef PREVIEW_PIXEL_CHECK
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
    const FLOAT magenta[4]{1,0,1,1};
    hostContext()->GetDevice(&device);
    if(SUCCEEDED(device->CreateRenderTargetView(b->texture,nullptr,&view)))hostContext()->ClearRenderTargetView(view.Get(),magenta);
#endif
}
// For a blend mode the host copies the whole frame before each draw, and its shaders read from that copy only the
// pixel they are about to write. Copy the part the picture lands on.
std::atomic<bool> copyParts{true};
struct Landing { const float* matrix; const FigureBuffer* picture; };
thread_local Landing drawing{};
using DrawObject=uint64_t(*)(BYTE*,BYTE*,BYTE*,FigureBuffer*);
DrawObject objectOriginal{};
uint64_t drawObject(BYTE* effect,BYTE* context,BYTE* target,FigureBuffer* picture){
    struct Restore { Landing prev; ~Restore(){drawing=prev;} } restore{drawing};
    // The host fills in the matrix before it copies the frame. Other shapes than a plain rectangle stay with the host.
    drawing={reinterpret_cast<const float*>(field<BYTE*>(effect,0x20)+0x1030),field<void*>(context,0x118)?nullptr:picture};
    return objectOriginal(effect,context,target,picture);
}
using DrawInto=uint64_t(*)(BYTE*,void*,FigureBuffer*,FigureBuffer*,void*);
DrawInto intoOriginal{};
uint64_t drawInto(BYTE* effect,void* how,FigureBuffer* target,FigureBuffer* picture,void* shape){ // the same into a buffer
    struct Restore { Landing prev; ~Restore(){drawing=prev;} } restore{drawing};
    drawing={reinterpret_cast<const float*>(field<BYTE*>(effect,0x20)+0x1030),shape?nullptr:picture};
    return intoOriginal(effect,how,target,picture,shape);
}
using CopyFrame=FigureBuffer**(*)(BYTE*,FigureBuffer**,uint64_t,double);
CopyFrame frameOriginal{};
FigureBuffer** copyFrame(BYTE* target,FigureBuffer** out,uint64_t asIs,double d){
    preview::Area area;
    const UINT w=field<UINT>(target,8),h=field<UINT>(target,12);
    if(_ReturnAddress()!=host::at<0x1370c8>() || !copyParts || !drawing.picture || !(asIs&0xff) || field<UINT>(target,0x14)!=1 ||
       !preview::landing(drawing.matrix,drawing.picture->w,drawing.picture->h,w,h,area))return frameOriginal(target,out,asIs,d);
    *out=newBuffer(w,h,field<UINT>(field<BYTE*>(target),0x138));
    markUnset(*out);
    if(area.left<area.right && area.top<area.bottom){
        const D3D11_BOX box{area.left,area.top,0,area.right,area.bottom,1};
        hostContext()->CopySubresourceRegion((*out)->texture,0,area.left,area.top,0,field<ID3D11Texture2D*>(target,0x20),0,&box);
    }
    return out;
}
// Every still picture object gets a copy of the cached picture in full size. Share the cached one instead. The host
// writes through a target or access view, a Direct2D surface or copyRegion, and hands textures out to filter
// plugins. Each of them goes through ownCopy first.
std::atomic<bool> shareStills{true};
preview::Shares shares;
void ownCopy(FigureBuffer* b){
    if(!b || !b->texture || !shares.has(b->texture))return;
    struct { ID3D11Texture2D* texture; D3D11_TEXTURE2D_DESC desc; } made{nullptr,b->desc};
    const auto desc=b->desc;
    reinterpret_cast<void(*)(void*,const D3D11_TEXTURE2D_DESC*,const void*,double)>(host::at<0x2006b0>())(&made,&desc,nullptr,0);
    const auto old=std::exchange(b->texture,made.texture);
    if(b->resource)std::exchange(b->resource,nullptr)->Release();
    hostContext()->CopyResource(b->texture,old);
    shares.leave(old);
    old->Release();
}
// In two places the host makes a buffer and at once fills it with CopyResource, on the context that it finds through
// that buffer. Such a buffer comes with a context of ours that takes this one call instead.
std::atomic<bool> lendCopies{true};
struct Filling { FigureBuffer* buffer; void* service; preview::Area part; bool share; };
thread_local Filling filling{};
void STDMETHODCALLTYPE fill(void*,ID3D11Resource*,ID3D11Resource* from){
    const auto f=std::exchange(filling,{});
    const auto context=hostContext();
    f.buffer->service=f.service;
    if(!f.share){
        const auto& a=f.part;
        const D3D11_BOX box{a.left,a.top,0,a.right,a.bottom,1};
        if(a.left<a.right && a.top<a.bottom)context->CopySubresourceRegion(f.buffer->texture,0,a.left,a.top,0,from,0,&box);
        return;
    }
    // It is about to be read, and the host has just drawn it.
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    Microsoft::WRL::ComPtr<ID3D11Resource> drawn;
    context->OMGetRenderTargets(1,&target,nullptr);
    if(target)target->GetResource(&drawn);
    if(drawn.Get()==from)context->OMSetRenderTargets(0,nullptr,nullptr);
    f.buffer->texture=static_cast<ID3D11Texture2D*>(from);
    f.buffer->texture->GetDesc(&f.buffer->desc);
    shares.add(f.buffer->texture);
}
void takeCopy(FigureBuffer* buffer,bool share,preview::Area part={}){
    static const auto table=[]{std::array<void*,48> t{};t[47]=reinterpret_cast<void*>(&fill);return t;}(); // CopyResource
    static const struct { void* const* table; } context{table.data()};
    static const struct { BYTE pad[0x110]; const void* context; } service{{},&context};
    filling={buffer,std::exchange(buffer->service,const_cast<void*>(static_cast<const void*>(&service))),part,share};
}
// Splitting a picture into objects copies it for each of them.
using MakeBuffer=FigureBuffer*(*)(FigureBuffer*,UINT,UINT,double);
MakeBuffer makeOriginal{};
FigureBuffer* makeBuffer(FigureBuffer* at,UINT w,UINT h,double d){
    if(_ReturnAddress()!=host::at<0x1b1b93>() || !shareStills || !lendCopies)return makeOriginal(at,w,h,d);
    const auto made=makeOriginal(at,0,0,d); // without a texture
    made->w=w;made->h=h;
    takeCopy(made,true);
    return made;
}
using CloneBuffer=FigureBuffer**(*)(FigureBuffer*,FigureBuffer**,double);
CloneBuffer cloneOriginal{};
using MakeView=void(*)(FigureBuffer*,void*,void*,void*);
MakeView resourceOriginal{},targetOriginal{},accessOriginal{};
thread_local const void* cloneSite{};
const void* cloning(){return cloneSite;}
FigureBuffer** cloneBuffer(FigureBuffer* from,FigureBuffer** out,double d){
    const auto site=_ReturnAddress();
    struct Site { ~Site(){cloneSite=nullptr;} } done;
    cloneSite=site;
    // A script that draws with a blend mode copies its target here and at once a second time in the same way.
    if(site==host::at<0x137665>() && copyParts){
        preview::Area part;
        *out=newBuffer(from->w,from->h,from->format);
        markUnset(*out);
        if(lendCopies && drawing.picture && preview::landing(drawing.matrix,drawing.picture->w,drawing.picture->h,from->w,from->h,part))takeCopy(*out,false,part);
        return out;
    }
    if(site!=host::at<0x291ea>() || !shareStills || !from->texture)return cloneOriginal(from,out,d);
    if(!from->resource)reinterpret_cast<MakeView>(host::at<0x1f5510>())(from,nullptr,nullptr,nullptr);
    const auto made=static_cast<FigureBuffer*>(hostAlloc(sizeof(FigureBuffer)));
    *made=*from;
    made->target=nullptr;made->access=nullptr;
    if(made->resource)made->resource->AddRef();
    shares.add(made->texture);
    *out=made;
    return out;
}
// A script's shader may read the picture that it draws to. The host has the target set by then and copies the whole
// picture for reading. When the shader is going to replace every pixel, read the picture itself and draw to a new one.
std::atomic<bool> tradeSources{true};
struct ShaderBuffer { void* table; FigureBuffer* copy; FigureBuffer* buffer; };
struct ScriptDraw { bool replaces; const void* shader; FigureBuffer* target; FigureBuffer* source; };
thread_local ScriptDraw scriptDraw{};
std::mutex shaderLock;
std::unordered_map<const void*,bool> fullShaders; // by the host's shader object, set again whenever it is loaded
using LoadShader=void(*)(void*,const void*,size_t);
LoadShader loadShaderOriginal{};
void loadShader(void* shader,const void* code,size_t size){
    loadShaderOriginal(shader,code,size);
    std::lock_guard hold(shaderLock);
    fullShaders[shader]=preview::writesAll(code,size);
}
using FindShader=void*(*)(const char*);
FindShader findShaderOriginal{};
void* findShader(const char* name){return const_cast<void*>(scriptDraw.shader=findShaderOriginal(name));}
using ScriptShader=int(*)(void*);
ScriptShader scriptShaderOriginal{};
int scriptShader(void* lua){ // obj.pixelshader(name,target,resources,constants,blend,sampler)
    struct Restore { ScriptDraw prev; ~Restore(){scriptDraw=prev;} } restore{scriptDraw};
    const auto api=*reinterpret_cast<BYTE* const*>(host::at<0x5c2f50>());
    const int count=field<int(*)(void*)>(api,0x90)(lua);
    const bool copies=count<5 || !strcmp(field<const char*(*)(void*,int,size_t*)>(api,0x10)(lua,5,nullptr),"copy");
    scriptDraw={copies};
    return scriptShaderOriginal(lua);
}
using SourceView=ID3D11ShaderResourceView*(*)(ShaderBuffer*,void*,void*,double);
SourceView sourceViewOriginal{};
ID3D11ShaderResourceView* sourceView(ShaderBuffer* self,void* x,void* y,double d){
    const auto original=[&]{return sourceViewOriginal(self,x,y,d);};
    const auto target=self->buffer;
    auto& draw=scriptDraw;
    if(!tradeSources || !draw.replaces || self->copy || !target || !target->texture)return original();
    FigureBuffer* made;
    if(draw.target==target){ // named once more
        made=static_cast<FigureBuffer*>(hostAlloc(sizeof(FigureBuffer)));
        *made=*draw.source;
        made->target=nullptr;made->access=nullptr;
        if(made->resource)made->resource->AddRef();
        shares.add(made->texture);
    }else{
        {
            std::lock_guard hold(shaderLock);
            const auto found=fullShaders.find(draw.shader);
            if(found==fullShaders.end() || !found->second)return original();
        }
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
        Microsoft::WRL::ComPtr<ID3D11Resource> drawn;
        hostContext()->OMGetRenderTargets(1,&view,nullptr);
        if(view)view->GetResource(&drawn);
        if(drawn.Get()!=target->texture || shares.has(target->texture))return original();
        made=newBuffer(target->w,target->h,target->format);
        if(memcmp(&made->desc,&target->desc,sizeof made->desc))hostContext()->CopyResource(made->texture,target->texture);
        else{
            std::swap(made->texture,target->texture);
            std::swap(made->target,target->target);
            std::swap(made->resource,target->resource);
            std::swap(made->access,target->access);
            markUnset(target);
            reinterpret_cast<void(*)(void*,FigureBuffer*,void*,void*)>(host::at<0x1ee000>())(target->service,target,nullptr,nullptr);
            draw.target=target;draw.source=made;
        }
    }
    self->copy=made;
    if(!made->resource)reinterpret_cast<MakeView>(host::at<0x1f5510>())(made,nullptr,nullptr,nullptr);
    return made->resource;
}
std::atomic<bool> keepRoom{true},roomy{false}; // roomy: while the host plays or saves
using ReleaseTexture=uint64_t(*)(ID3D11Texture2D**,void*,double,double);
ReleaseTexture releaseOriginal{};
uint64_t releaseTexture(ID3D11Texture2D** at,void* b,double c,double d){
    if(!*at)return releaseOriginal(at,b,c,d);
    if(shares.leave(*at))return std::exchange(*at,nullptr)->Release();
    if(!preview::views.on && !roomy)return releaseOriginal(at,b,c,d);
    // What the host's store of released textures does not take or drops for it is gone.
    const auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    const auto desc=field<D3D11_TEXTURE2D_DESC>(at,8);
    const auto before=field<uint64_t>(service,0x100);
    const auto result=releaseOriginal(at,b,c,d);
    const auto gone=int64_t(before+preview::Room::bytes(desc)-field<uint64_t>(service,0x100));
    if(gone>0 && preview::views.on)preview::views.released(gone);
    if(roomy)preview::room.released(desc,gone>0,GetTickCount64());
    return result;
}
// Up to half of the video memory Windows grants the process. The setting itself stays as it is.
uint64_t mostRoom(ID3D11DeviceContext* context){
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIAdapter3> memory;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    context->GetDevice(&device);
    if(FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter.As(&memory)) ||
       FAILED(memory->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)))return 0;
    return info.Budget/2;
}
using CreateTexture=void(*)(ID3D11Texture2D**,const D3D11_TEXTURE2D_DESC*,const void*,double);
CreateTexture createOriginal{};
void createTexture(ID3D11Texture2D** at,const D3D11_TEXTURE2D_DESC* wanted,const void* data,double d){
    const auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    const auto desc=*wanted;
    const auto before=field<uint64_t>(service,0x100);
    createOriginal(at,wanted,data,d);
    if(!roomy || field<uint64_t>(service,0x100)<before)return; // one was there
    const auto more=preview::room.missed(desc,GetTickCount64());
    if(!more)return;
    std::atomic_ref limit(*reinterpret_cast<uint64_t*>(service+0xf8));
    const auto now=limit.load();
    if(now && now+more<=preview::room.most([]{return mostRoom(hostContext());},GetTickCount64()))limit=now+more;
}
void usualRoom(){
    const auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    preview::room.clear();
    if(createOriginal && service)std::atomic_ref(*reinterpret_cast<uint64_t*>(service+0xf8))=uint64_t(std::max(field<int>(service,0x20),0))<<20;
}
void resourceView(FigureBuffer* b,void* x,void* y,void* z){
    preview::views.get(b->texture,&b->resource,[&](auto){resourceOriginal(b,x,y,z);});
}
void targetView(FigureBuffer* b,void* x,void* y,void* z){
    ownCopy(b);
    preview::views.get(b->texture,&b->target,[&](auto){targetOriginal(b,x,y,z);});
}
void accessView(FigureBuffer* b,void* x,void* y,void* z){
    ownCopy(b);
    preview::views.get(b->texture,&b->access,[&](auto){accessOriginal(b,x,y,z);});
}
using GetSurface=void*(*)(void*,FigureBuffer*,double);
GetSurface surfaceOriginal{};
void* getSurface(void* out,FigureBuffer* b,double d){ownCopy(b);return surfaceOriginal(out,b,d);}
using CopyRegion=void(*)(FigureBuffer*,FigureBuffer*,int,int,int,int);
CopyRegion regionOriginal{};
void copyRegion(FigureBuffer* to,FigureBuffer* from,int x,int y,int w,int h){ownCopy(to);regionOriginal(to,from,x,y,w,h);}
using DescribeInput=void(*)(void*,void*,void*,void*,FigureBuffer*); // just before a filter plugin gets its picture
DescribeInput inputOriginal{};
void describeInput(void* effect,void* context,void* a,void* b,FigureBuffer* picture){ownCopy(picture);inputOriginal(effect,context,a,b,picture);}
using NamedPicture=FigureBuffer*(*)(void*,uint64_t,uint64_t);
NamedPicture sourceOriginal{},resultOriginal{};
FigureBuffer* sourcePicture(void* name,uint64_t a,uint64_t b){const auto p=sourceOriginal(name,a,b);ownCopy(p);return p;}
FigureBuffer* resultPicture(void* name,uint64_t a,uint64_t b){const auto p=resultOriginal(name,a,b);ownCopy(p);return p;}
// The host draws every rectangle from one vertex buffer per format and rewrites it with UpdateSubresource before each
// draw. The GPU then stops until the draw before has read it. Discarding the old contents needs no wait.
std::atomic<bool> freshVertices{true};
struct Vertices { ID3D11Buffer* buffer; UINT count,stride; uint64_t topology; const void* data; };
static_assert(offsetof(Vertices,data)==0x18);
using SendVertices=void(*)(Vertices*);
SendVertices positionsOriginal{},normalsOriginal{};
bool sendVertices(Vertices* v,UINT stride){
    const D3D11_BUFFER_DESC wanted{v->count*stride,D3D11_USAGE_DYNAMIC,D3D11_BIND_VERTEX_BUFFER,D3D11_CPU_ACCESS_WRITE,0,0};
    if(v->buffer){
        D3D11_BUFFER_DESC desc;
        v->buffer->GetDesc(&desc);
        const bool dynamic=desc.Usage==D3D11_USAGE_DYNAMIC;
        if(dynamic && freshVertices && desc.ByteWidth==wanted.ByteWidth){
            D3D11_MAPPED_SUBRESOURCE to;
            if(SUCCEEDED(hostContext()->Map(v->buffer,0,D3D11_MAP_WRITE_DISCARD,0,&to))){
                memcpy(to.pData,v->data,wanted.ByteWidth);
                hostContext()->Unmap(v->buffer,0);
                return true;
            }
        }
        if(!dynamic && !freshVertices)return false;
        std::exchange(v->buffer,nullptr)->Release(); // the host makes its own when there is none
    }
    if(!freshVertices)return false;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    hostContext()->GetDevice(&device);
    const D3D11_SUBRESOURCE_DATA data{v->data};
    if(FAILED(device->CreateBuffer(&wanted,&data,&v->buffer)))return false;
    v->stride=stride;
    return true;
}
void sendPositions(Vertices* v){if(!sendVertices(v,0x1c))positionsOriginal(v);}
void sendNormals(Vertices* v){if(!sendVertices(v,0x28))normalsOriginal(v);}
// The host shows each picture on time by polling the clock on the UI thread for up to 16 ms while it
// holds the playback lock, which also keeps the render thread from queuing finished pictures.
// Shrink that window to 1 ms and sleep through the rest without the lock.
constexpr double pollWindow=0.016,shortWindow=0.001;
using UpdateVideo=void(*)(BYTE*);
UpdateVideo updateOriginal{};
HANDLE waitTimer{};
std::atomic<bool> yieldWait{true};
bool setPollWindow(double from,double to){
    auto value=const_cast<uint8_t*>(host::at<0x4c6f98>());
    DWORD old{};
    if(memcmp(value,&from,sizeof from) || !VirtualProtect(value,sizeof to,PAGE_READWRITE,&old))return false;
    memcpy(value,&to,sizeof to);
    VirtualProtect(value,sizeof to,old,&old);
    return true;
}
void setWait(bool on){
    yieldWait=on;
    if(!updateOriginal)return;
    if(on)setPollWindow(pollWindow,shortWindow);
    else setPollWindow(shortWindow,pollWindow);
}
// Seconds until the next queued picture is due, or a negative value without one.
double untilNext(BYTE* player){
    if(!field<BYTE>(player,0x3a8))return -1;
    auto lock=reinterpret_cast<int(*)(void*)>(host::at<0x2df918>());
    auto unlock=reinterpret_cast<int(*)(void*)>(host::at<0x2df920>());
    if(lock(player+0x278))return -1;
    double left=-1;
    const auto index=field<UINT>(player,0x538);
    if(field<uint64_t>(player,0x4e0)>index){
        const auto slot=(field<uint64_t>(player,0x4d8)+index)&(field<uint64_t>(player,0x4d0)-1);
        const auto frame=field<int>(field<BYTE**>(player,0x4c8)[slot]);
        const auto scene=field<BYTE*>(player,0x368);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const double speed=field<double>(player,0x4b0);
        const double clock=double(now.QuadPart-field<int64_t>(player,0x4a0))/double(field<int64_t>(player,0x4a8))*speed;
        const double due=double(field<int>(scene,0x98))*frame/field<int>(scene,0x94);
        if(speed>0 && due-clock<=pollWindow)left=(due-clock)/speed;
    }
    unlock(player+0x278);
    return left;
}
void updateVideo(BYTE* player){
    // Like the host, show at most a few pictures before going back to the message loop.
    for(int waits=0;;++waits){
        if(preview::timeline.on){ // the pictures in the queue and the playback clock in seconds
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            preview::timeline.add("update_begin",int(field<uint64_t>(player,0x4e0)),
                double(now.QuadPart-field<int64_t>(player,0x4a0))/double(field<int64_t>(player,0x4a8))*field<double>(player,0x4b0));
        }
        updateOriginal(player);
        if(preview::timeline.on)preview::timeline.add("update_end",int(field<uint64_t>(player,0x4e0)));
        const double left=yieldWait && waits<4?untilNext(player):-1;
        if(!(left>shortWindow/2))return;
        LARGE_INTEGER due;
        due.QuadPart=-int64_t((left-shortWindow/2)*1e7);
        if(SetWaitableTimerEx(waitTimer,&due,0,nullptr,nullptr,nullptr,0))WaitForSingleObject(waitTimer,200);
    }
}
double tscHz=0;
uint64_t threadCycles(){
    ULONG64 c{};
    QueryThreadCycleTime(GetCurrentThread(),&c);
    return c;
}
// Benchmark only: cycles the render thread spent computing versus the task's wall time.
// The gap is waiting, mostly for the GPU or for room in the playback buffer.
void renderTask(VideoTask* task){
    if(!watching || !direct || task->kind!=3 || task->number<0 ||
       task->table!=host::at<0x4beb10>() || !task->callback || *task->callback!=host::at<0x4be298>() ||
       task->number<*reinterpret_cast<const int*>(task->worker+0x220))
        return renderOriginal(task);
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
    ~ColorTarget(){reinterpret_cast<void(*)(void*)>(const_cast<uint8_t*>(host::at<0x1f2880>()))(this);}
};
static_assert(offsetof(ColorTarget,rgba)==0x20 && offsetof(ColorTarget,rest)==40);
std::optional<ColorTarget> color;
// Benchmark only, off by default: GPU time of the color pass and the copy or scale into the queue. With these
// queries in flight the NVIDIA driver keeps what every draw frees, about 1 KB each, up to a gigabyte.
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
    if(bench.clock){
        if(!gpuClock)gpuClock.emplace();
        gpuClock->begin(device.Get(),queue.encoder.Get());
    }
    // The color pass and queue copy share one immediate context, so the next pass can reuse the target.
    if(!color || color->service!=src->service || color->w!=w || color->h!=h){
        auto& buffer=color.emplace();
        buffer.service=src->service;
        reinterpret_cast<void(*)(void*,UINT,UINT)>(host::at<0x1f2a70>())(&buffer,w,h);
        if(!buffer.rgba){color.reset();if(gpuClock)gpuClock->end();*frame={};return false;}
    }
    auto shader=*static_cast<unsigned char**>(out)+0xb0;
    reinterpret_cast<void(*)(void*,void*,ID3D11ShaderResourceView*,int)>(host::at<0x1f21f0>())(shader,&*color,original.Get(),0);
    const bool pushed=queue.push(frame,out,color->rgba,true);
    if(gpuClock)gpuClock->end();
    if(!pushed)return false;
    if(fits){
        if(stats.storedW && (stats.storedW!=frame->w || stats.storedH!=frame->h))++stats.resizes;
        stats.storedW=frame->w;stats.storedH=frame->h;
        if(frame->w<w || frame->h<h)++stats.scaled;
        if(!ready)++stats.seeded;
    }
    return true;
}
// Reading a picture back made the host wait for the GPU. Without that the render thread can get tens of frames ahead
// of a busy GPU. Presenting then waits for all of them, and by that time the host drops the queued frames as late.
// Stay one frame ahead: waiting for every frame would keep the CPU and the GPU from working at the same time.
std::atomic<bool> pace{true};
int frameNumber(const void* image){int n;memcpy(&n,static_cast<const BYTE*>(image)-8,sizeof n);return n;} // for the benchmark
uintptr_t readFrame(void* out,Source* src) {
    if(_ReturnAddress()!=host::at<0x28ba35>() || !src)return readOriginal(out,src);
    auto start=Clock::now();
    const auto c0=threadCycles();
    const int number=preview::timeline.on?frameNumber(out):-1;
    preview::timeline.add("read_begin",number);
    preview::commands.frame();
    bool gpu=false;
    preview::Mark earlier;
    {
        std::scoped_lock lock(gate,figureGate);
        queue.forget(out);
        if(direct && !bench.verify && (fitted() || (!layoutKnown && preload)) && !failed){
            try{gpu=send(out,src);}catch(...){gpu=false;}
            if(gpu){
                sendFailures=0;
                if(pace)earlier=queue.before(1);
                preview::timeline.follow(queue.fence.Get(),queue.pushed,number);
            }
            else if(fitted() && !queue.full && persistent(sendFailures)){failed=true;failure=2;}
            if(!gpu)preload=false;
        }
    }
    earlier.wait(); // not under the locks, the UI thread shows pictures under them
    uintptr_t ret=gpu?0:readOriginal(out,src);
    preview::timeline.add("read_end",number,gpu);
#ifdef PREVIEW_PIXEL_CHECK
    if(bench.verify && !gpu && matchesPicture(out,src->w,src->h)){
        int number{};
        memcpy(&number,static_cast<BYTE*>(out)-8,sizeof number);
        auto& p=rgbaView(out);
        if(number>=0 && number<240 && number%20==0){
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
    if(site!=host::at<0x89d80>() && site!=host::at<0x8fd41>())return displayOriginal(target,image);
    bool queued=false,shown=false;
    MappedPicture fallback;
    const int number=preview::timeline.on?frameNumber(image):-1;
    preview::timeline.add("show_begin",number);
    {
        std::lock_guard lock(gate);
        auto next=layout(target);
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
            }
        }
        // After a single missed frame keep the previous picture instead of uncovering the host's old one.
        if(!shown && screen.child && !(queued && ready && !failed))screen.hide();
    }
    uintptr_t ret=0;
    if(fallback.staging || !queued)ret=displayOriginal(target,image);
    preview::timeline.add("show_end",number,shown);
    if(watching && (!queued || shown || fallback.staging)){
        std::lock_guard lock(gate);
        const auto now=Clock::now();
        if(!stats.displayed++)stats.first=now;
        else{
            const double gap=std::chrono::duration<double,std::milli>(now-stats.last).count();
            stats.longest=std::max(stats.longest,gap);
            stats.drift+=std::abs(gap-frameMs);
        }
        stats.last=now;
    }
    return ret;
}
std::atomic<bool> keepViews{true};
using scriptsJit=preview::Scripts<0>;
using scriptsLua=preview::Scripts<1>;
// Benchmark only: key=value lines in PreviewBench.flag, applied when a playback starts.
void loadBench(){
    std::ifstream f(csv.parent_path()/L"PreviewBench.flag");
    std::string line;
    bench.commands=bench.counts=bench.trace=false;
    while(std::getline(f,line)){
        auto eq=line.find('=');
        if(eq==std::string::npos)continue;
        auto key=line.substr(0,eq);
        bool on=line.compare(eq+1,1,"1")==0;
        if(key=="direct")direct=on;
        else if(key=="seed")bench.seed=on;
        else if(key=="recover")bench.recover=on;
        else if(key=="clock")bench.clock=on;
        else if(key=="commands")bench.commands=on;
        else if(key=="counts")bench.counts=on;
        else if(key=="trace")bench.trace=on;
        else if(key=="wait")setWait(on);
        else if(key=="figures")gpuFigures=on;
        else if(key=="texts")gpuTexts=on;
        else if(key=="patterns")sharedPatterns=on;
        else if(key=="tags")ownTags=on;
        else if(key=="outlines")directOutlines=on;
        else if(key=="ahead")readAhead=on;
        else if(key=="blocks")reuseBlocks=on;
        else if(key=="stills")countOnce=on;
        else if(key=="models")keepModels=on;
        else if(key=="parts")copyParts=on;
        else if(key=="shares")shareStills=on;
        else if(key=="views")keepViews=on;
        else if(key=="pace")pace=on;
        else if(key=="vertices")freshVertices=on;
        else if(key=="room")keepRoom=on;
        else if(key=="lend")lendCopies=on;
        else if(key=="reads")tradeReads=on;
        else if(key=="strokes")gpuStrokes=on;
        else if(key=="sources")tradeSources=on;
        else if(key=="scripts")scriptsJit::on=scriptsLua::on=on;
#ifdef PREVIEW_PIXEL_CHECK
        else if(key=="verify")bench.verify=on;
#endif
    }
}
bool viewsReady=false,scriptsReady=false;
void onState(void*) {
    bool playing=editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_PLAY;
    EDIT_INFO info{};
    if(playing && !csv.empty())editor->get_edit_info(&info,sizeof info);
    std::scoped_lock lock(gate,figureGate);
    if(playing)frameMs=info.rate>0?1000.*info.scale/info.rate:0;
    if(playing && !csv.empty())loadBench();
    if(playing && bench.trace)preview::timeline.start();
    if(playing && (bench.commands || bench.counts))preview::commands.start(hostContext(),bench.counts,tscHz);
    watching=playing;
    preview::views.on=playing && keepViews && viewsReady;
    roomy=keepRoom && createOriginal && editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT;
    if(!roomy)usualRoom();
    if(!playing && stats.requests) {
        previous=stats;
        if(!csv.empty()) {
            std::error_code e;
            bool fresh=!fs::exists(csv,e) || fs::file_size(csv,e)==0;
            std::ofstream f(csv,std::ios::app);
            if(fresh)f<<"direct,requests,scaled,displayed,fps,bytes,ms,sent,presented,missed,failure,box_x,box_y,box_w,box_h,"
                "zoom,ready,stored_w,stored_h,mapped,peak_shared,startup_ms,resizes,centered,"
                "format,seed,recover,seeded,dropped,gpu_ms,gpu_frames,"
                "tasks,task_ms,task_cpu_ms,read_cpu_ms,render_tid,figures,draws,shader_draws,"
                "drift_ms,longest_ms,texts,text_draws,mixed_texts\n";
            f<<direct.load()<<','<<stats.requests<<','<<stats.scaled<<','<<stats.displayed<<','<<stats.fps()
             <<','<<stats.bytes<<','<<stats.ms<<','<<stats.sent<<','<<stats.presented<<','<<stats.missed<<','<<failure
             <<','<<last.box.x<<','<<last.box.y<<','<<last.box.w<<','<<last.box.h<<','<<last.zoom<<','<<ready
             <<','<<stats.storedW<<','<<stats.storedH<<','<<stats.mapped<<','<<queue.peakBytes<<','<<stats.startupMs()
             <<','<<stats.resizes<<','<<stats.centered<<','<<stats.format<<','<<bench.seed
             <<','<<bench.recover<<','<<stats.seeded<<','<<stats.dropped<<','<<stats.gpuMs<<','<<stats.gpuFrames
             <<','<<stats.tasks<<','<<stats.taskMs<<','<<(tscHz?stats.taskCycles*1000/tscHz:0)
             <<','<<(tscHz?stats.readCycles*1000/tscHz:0)<<','<<stats.renderThread
             <<','<<gpuFigures.load()<<','<<stats.draws<<','<<stats.shaderDraws
             <<','<<(stats.displayed>1?stats.drift/(stats.displayed-1):0)<<','<<stats.longest
             <<','<<gpuTexts.load()<<','<<stats.texts<<','<<stats.mixedTexts<<'\n';
            auto path=csv.parent_path()/"visibility064.csv";
            bool first=!fs::exists(path,e) || fs::file_size(path,e)==0;
            std::ofstream v(path,std::ios::app);
            if(first)v<<"culled,clipped,camera_culled,camera_clipped,skipped_pixels\n";
            v<<stats.culled<<','<<stats.clipped<<','<<stats.cameraCulled<<','
             <<stats.cameraClipped<<','<<stats.skippedPixels<<'\n';
        }
    }
    preview::commands.asker=&cloning;
    if(!playing){
        preview::timeline.save(csv.parent_path()/"trace.csv");
        preview::commands.save(csv.parent_path()/"commands.csv");
        preview::views.clear();
        painter={};textPainter={};
        {std::lock_guard hold(movies.lock);movies.shown.clear();}
        {std::lock_guard hold(lastRead.lock);lastRead.picture.reset();}
        {std::lock_guard hold(blocks.lock);blocks.clear();}
        models.clear(false);
        gpuClock.reset();
        screen.close();color.reset();queue.finish();ready=failed=layoutKnown=preload=false;failure=sendFailures=drawFailures=0;stats={};
    }
}
bool install() try {
    wchar_t file[32768]{};
    auto n=GetModuleFileNameW(nullptr,file,32768);
    if(!n || n>=32768)return false;
    auto disk=nsb::Image::fromFile(file);
    if(!disk || !host::find(*disk))return false;
    rdata=nsb::Image::fromModule(GetModuleHandleW(nullptr))->section(".rdata");
    // Another plugin may have patched the same code. Each part is only used while it is as the file has it.
    const auto same=[&](std::initializer_list<uint32_t> names,size_t bytes=32){
        return std::all_of(names.begin(),names.end(),[&](uint32_t r){return !memcmp(disk->at(host::rva(r)),host::base+host::rva(r),bytes);});
    };
    if(!same({0x28ba30,0x1f0c40,0x830e0,0x1f2a70,0x1f21f0,0x1f2880,0x89d7b,0x8fd3c}))return false;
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
    const auto hook=[&](uint32_t name,auto replacement,auto& original){g->add(host::entry(*disk,name),replacement,original);};
    hook(0x1f0c40,readFrame,readOriginal);
    hook(0x830e0,displayFrame,displayOriginal);
    if(!csv.empty() && same({0x29a590,0x29a69e}))
        hook(0x29a590,renderTask,renderOriginal);
    bool compatible=same({0x29ce30,0x29b930,0x29bad0,0x29b9ca,0x29bba5,0x29bbe2,0x29bf1a,0x29c024,0x1f4850,0x2eb4c4});
    if(compatible)
        hook(0x29bad0,drawFigure,drawOriginal);
    compatible=compatible && same({0x1b7630,0x294b55,0x1b77eb,0x139ea0,0x2923a0,0x292560,0x12d920,0x1c1690,0x139d90,0x136ca0,0x12f8e0});
    if(compatible)
        hook(0x1b7630,loadFigure,loadOriginal);
    const bool sameText=same({0x1f7fd0,0x1f8001,0x1f8041,0x1f8080,0x1f80b0,0x1f8100,0x1ebc40,0x1ebc7a,0x1ebcf4,0x1feee0,0x1f8cd0,0x1f8d55,0x1f909f,0x1f9133,
                0x1ebe20,0x1ebf5b,0x1f9bf0,0x1f9c28,0x1f9600,0x1f966d,0x1f7d80,0x1f7d9f,0x1bbafa,0x1bbb07,0x1bc9b5,0x1bca01,0x27a34d,0x27a359});
    if(sameText){
        hook(0x1f7fd0,renderText,textOriginal);
        hook(0x1ebe20,drawOutline,outlineOriginal);
        hook(0x1f9bf0,colorGlyph,colorOriginal);
        hook(0x1f9600,textImage,imageOriginal);
        hook(0x1f7d80,strikeLine,strikeOriginal);
    }
    if(same({0x13570},0x1ec) && same({0x134f0},0x7d))
        hook(0x13570,buildRegex,regexOriginal);
    knownOutlineCall=sameText && same({0x1f8d78},0xe8) && same({0x1f927a},0x2c);
    if(same({0xbb670},0x1e0))
        hook(0xbb670,searchTag,searchOriginal);
    if(same({0x1b9570},0xbb) && same({0x1b9930},0x40) && same({0x2913b0},0x102) && same({0x22ad0},0x40))
        hook(0x1b9570,preloadMovie,preloadOriginal);
    if(same({0x24b5b0},0x1e9) && same({0x2b300},0x87) && same({0x1e6320},0x1c0) && same({0x22330}))
        hook(0x1e6320,convertPicture,convertOriginal);
    if(same({0x2f98b0},0x90) && same({0x2b300},0x87)){
        hook(0x2f98cc,alignedAlloc,allocOriginal);
        hook(0x2f98b0,alignedFree,freeOriginal);
    }
    if(same({0x29090},0x70))
        hook(0x29090,loadStill,stillOriginal);
    const auto modelCode=avihook::functions(*disk);
    for(const auto& f:modelCode)if(f.BeginAddress==host::rva(0x1e7090)){
        const auto size=f.EndAddress-f.BeginAddress;
        materialSize=size==1697?0x60:size==2577?0x68:0;
    }
    if(materialSize && same({0x1623a0},0x2c5) && same({0x24c60,0x1e7090,0x294300})){
        hook(0x24c60,getModel,getModelOriginal);
        hook(0x1e7090,drawModel,drawModelOriginal);
        hook(0x294300,output,outputOriginal);
    }
    const bool sameDraw=same({0x136ca0},0x7e0) && same({0x1f2b30},0x100) && same({0x1f4850,0x2eb4c4});
    if(sameDraw){
        hook(0x136ca0,drawObject,objectOriginal);
        hook(0x1f2b30,copyFrame,frameOriginal);
    }
    copyParts=sameDraw;
    const bool sameBuffers=same({0x29090},0x3b0) && same({0x137490},0x2f0) && same({0x1f50a0,0x200870,0x2006b0,0x1f5510,0x1f55f0,0x1f56c0,
        0x1ebc40,0x1f4fe0,0x237580,0x23ca10,0x23d680,0x2eb4c4,0x1f4850});
    shareStills=viewsReady=sameBuffers;
    if(sameBuffers){
        hook(0x1f50a0,cloneBuffer,cloneOriginal);
        lendCopies=sameDraw && same({0x1b11b0},0xbef) && same({0x1f4780},0xc3);
        if(lendCopies){
            hook(0x1f4780,makeBuffer,makeOriginal);
            hook(0x137490,drawInto,intoOriginal);
        }
        hook(0x200870,releaseTexture,releaseOriginal);
        hook(0x2006b0,createTexture,createOriginal);
        if(same({0x2717a0},0x496) && same({0x26dd40},0x8d) && same({0x1f1330},0x16f) && same({0x2726d0,0x1ee000})){
            hook(0x1f1330,loadShader,loadShaderOriginal);
            hook(0x2726d0,findShader,findShaderOriginal);
            hook(0x2717a0,scriptShader,scriptShaderOriginal);
            hook(0x26dd40,sourceView,sourceViewOriginal);
        }
        hook(0x1f5510,resourceView,resourceOriginal);
        hook(0x1f55f0,targetView,targetOriginal);
        hook(0x1f56c0,accessView,accessOriginal);
        hook(0x1ebc40,getSurface,surfaceOriginal);
        hook(0x1f4fe0,copyRegion,regionOriginal);
        hook(0x237580,describeInput,inputOriginal);
        hook(0x23ca10,sourcePicture,sourceOriginal);
        hook(0x23d680,resultPicture,resultOriginal);
    }
    if(same({0x206920,0x139c70},0x5c)){
        hook(0x206920,sendPositions,positionsOriginal);
        hook(0x139c70,sendNormals,normalsOriginal);
    }
    const bool sameWait=same({0x28ba70,0x28bbd8,0x28bc0c,0x28bc34,0x28bca2,0x28bd00,0x28be2e,0x2df918,0x2df920}) && same({0x4c6f98},8);
    waitTimer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if(sameWait && waitTimer)
        hook(0x28ba70,updateVideo,updateOriginal);
    g->enable();
    hooks=g.release();
    // The host loads these later from the same place.
    scriptsReady=scriptsJit::install(LoadLibraryW((folder/L"luaJIT.dll").c_str()));
    scriptsReady|=scriptsLua::install(LoadLibraryW((folder/L"lua.dll").c_str()));
    return true;
} catch(...){return false;}
fs::path settings;
// Everything the settings window can switch, in its order.
struct Option {
    int id;
    const wchar_t* key;
    bool initial;
    std::array<std::atomic<bool>*,2> flags;
    bool(*found)(); // the host has the code as we know it and nobody else changed it
    int parent;     // works only together with this one
    const wchar_t* hint;
    bool chosen=initial;
};
Option options[]{
    {IDC_DIRECT,L"Direct3D",true,{&direct},[]{return true;},0,
        L"描いた映像を CPU に読み戻さず、GPU から直接表示します。外すと AviUtl2 の標準の表示に戻り、下の 4 つも働きません。"},
    {IDC_FIGURES,L"Figures",false,{&gpuFigures},[]{return drawOriginal!=nullptr;},IDC_DIRECT,
        L"円や多角形などを Direct2D の代わりに計算シェーダーで描きます。輪郭の滑らかさが標準の描画と少し変わります。編集画面と書き出しは標準の描画のままです。"},
    {IDC_STROKES,L"Strokes",true,{&gpuStrokes},[]{return drawOriginal!=nullptr;},IDC_FIGURES,
        L"ライン幅を指定した図形も計算シェーダーで描きます。輪郭の滑らかさが標準の描画と少し変わります。"},
    {IDC_TEXTS,L"Texts",false,{&gpuTexts},[]{return textOriginal!=nullptr;},IDC_DIRECT,
        L"文字を Direct2D の代わりに GPU のシェーダーで描きます。輪郭の滑らかさが標準の描画と少し変わります。編集画面と書き出しは標準の描画のままです。"},
    {IDC_PACE,L"Pace",true,{&pace},[]{return true;},IDC_DIRECT,
        L"GPU の処理が追いつかない作品で、描画が何フレームも先に進んで表示が止まるのを防ぎます。"},
    {IDC_AHEAD,L"ReadAhead",true,{&readAhead},[]{return preloadOriginal!=nullptr;},0,
        L"動画の読み込みを待つ時間を減らします。同時に映る動画の 3 フレーム分が ImageCacheSize を超える場合は先読みしません。"},
    {IDC_BLOCKS,L"ReuseMemory",true,{&reuseBlocks},[]{return allocOriginal!=nullptr;},0,
        L"1 MiB 以上のメモリーを Windows に返さず、次の確保に使います。再生中のメモリー使用量が最大 128 MiB 増えます。"},
    {IDC_VIEWS,L"ReuseViews",true,{&keepViews},[]{return viewsReady;},0,
        L"テクスチャを描画に使うためのビューを、毎回作り直さずに残します。再生を止めると解放します。"},
    {IDC_YIELD,L"YieldWait",true,{&yieldWait},[]{return updateOriginal!=nullptr;},0,
        L"次の映像の表示時刻を待つ間、描画スレッドが完成した映像を渡せるようにします。CPU の使用量も減ります。"},
    {IDC_VERTICES,L"Vertices",true,{&freshVertices},[]{return positionsOriginal!=nullptr;},0,
        L"四角形を描くたびに GPU の完了を待つのをやめます。オブジェクトや分割の数が多い作品で差が出ます。"},
    {IDC_ROOM,L"TextureCache",true,{&keepRoom},[]{return createOriginal!=nullptr;},0,
        L"上限が足りずにテクスチャを作り直しているときだけ、再生中と書き出し中に上限を広げます。Windows が割り当てる VRAM の半分まで使います。"},
    {IDC_SCRIPTS,L"Scripts",true,{&scriptsJit::on,&scriptsLua::on},[]{return scriptsReady;},0,
        L"設定値だけが違うスクリプトを解析し直さず、解析済みの関数に値を渡して実行します。"},
    {IDC_SOURCES,L"ShaderSources",true,{&tradeSources},[]{return scriptShaderOriginal!=nullptr;},0,
        L"obj.pixelshader が同じ画像を読みながら上書きするとき、画像全体の複製を省きます。全画素を書き換えるシェーダーだけが対象です。"},
    {IDC_PARTS,L"BlendParts",true,{&copyParts},[]{return objectOriginal!=nullptr;},0,
        L"「通常」以外の合成モードで、画面全体ではなくオブジェクトが載る範囲だけを複製します。"},
    {IDC_SHARES,L"SharePictures",true,{&shareStills},[]{return cloneOriginal!=nullptr;},0,
        L"画像ファイルを毎フレーム複製せず、効果やスクリプトが書き込む直前に複製します。"},
    {IDC_LEND,L"ShareParts",true,{&lendCopies},[]{return makeOriginal!=nullptr;},IDC_SHARES,
        L"個別オブジェクトへの分割で、同じ画像を個数分だけ複製するのをやめます。スクリプトの仮想バッファへの合成でも複製を減らします。"},
    {IDC_READS,L"MovieReads",true,{&tradeReads},[]{return convertOriginal!=nullptr;},0,
        L"入力プラグインが書いた画像を、複製せずに受け取ります。対象は YUY2 と 64 ビットの形式です。"},
    {IDC_STILLS,L"CountStills",true,{&countOnce},[]{return stillOriginal!=nullptr;},0,
        L"同じ画像を何か所で使っても 1 枚と数え、VramCacheSize の上限に達して GPU へ送り直すのを防ぎます。"},
    {IDC_MODELS,L"Models",true,{&keepModels},[]{return outputOriginal && modelsRight;},0,
        L"モデルファイルの頂点を毎フレーム作り直しません。三角形 10 万個のモデルで最大約 31 MiB のメモリーを使います。"},
    {IDC_TAGS,L"Tags",true,{&ownTags,&sharedPatterns},[]{return regexOriginal || searchOriginal;},0,
        L"<s60> などの制御文字を探す正規表現を、テキストごとに毎フレーム組み立てるのをやめます。"},
};
Option* option(int id){
    const auto found=std::find_if(std::begin(options),std::end(options),[&](auto& o){return o.id==id;});
    return found==std::end(options)?nullptr:found;
}
bool usable(const Option& o){return hooks && o.found();}
bool active(const Option& o){return o.chosen && usable(o) && (!o.parent || active(*option(o.parent)));}
void applyOptions(){
    for(const auto& o:options)for(auto flag:o.flags)if(flag)*flag=active(o);
    setWait(yieldWait);
}
void loadSettings(){
    wchar_t file[32768]{};
    HMODULE self{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&loadSettings),&self);
    const auto n=GetModuleFileNameW(self,file,32768);
    if(!n || n>=32768)return;
    settings=fs::path(file).replace_extension(L".ini");
    for(auto& o:options)o.chosen=GetPrivateProfileIntW(L"PreviewDirect",o.key,o.initial,settings.c_str())!=0;
}
bool saveSettings(){
    bool saved=!settings.empty();
    for(const auto& o:options)saved=saved && WritePrivateProfileStringW(L"PreviewDirect",o.key,o.chosen?L"1":L"0",settings.c_str());
    return saved;
}
// Why the built-in NestedSceneBoost is not running. Empty while it is.
std::wstring nestedOff;
void startNested(){
    // A separate NestedSceneBoost.aux2 replaces the same functions. If it came first, leave them to it.
    if(GetModuleHandleW(L"NestedSceneBoost.aux2")){nestedOff=L"別に導入した NestedSceneBoost.aux2 が動作しています。";return;}
    // Its pictures live in the host's cache and are released by code in here, so stay loaded.
    HMODULE pin{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&startNested),&pin);
    const auto step=nsb::install();
    if(!step.empty())nestedOff=L"この AviUtl2 では使えません。検査に失敗した項目: "+step;
}
void enableChecks(HWND w){
    for(const auto& o:options) // a parent comes before what depends on it
        EnableWindow(GetDlgItem(w,o.id),usable(o) && (!o.parent || (IsDlgButtonChecked(w,o.parent) && IsWindowEnabled(GetDlgItem(w,o.parent)))));
    EnableWindow(GetDlgItem(w,IDC_NESTED),nestedOff.empty());
    EnableWindow(GetDlgItem(w,IDC_LIMIT_MB),nestedOff.empty() && IsDlgButtonChecked(w,IDC_NESTED));
}
void showResult(HWND w){
    Counts c;
    {std::lock_guard lock(gate);c=previous;}
    wchar_t text[640]=L"まだ再生していません。";
    if(c.requests)swprintf_s(text,L"再生速度 %.2f fps　先読みサイズ %u × %u\nDirect3D 11 で表示 %llu / %llu 枚　表示失敗 %llu 枚　CPU への読み戻し %llu 枚\n"
        L"図形　GPU %u 回　Direct2D %u 回　画面外で省略 %u 回　部分描画 %u 回\n文字　GPU %u 回　うち一部を Direct2D %u 回",
        c.fps(),c.storedW,c.storedH,c.presented,c.displayed,c.missed,c.requests-c.sent+c.mapped,
        c.shaderDraws,c.draws,c.culled,c.clipped,c.texts,c.mixedTexts);
    SetDlgItemTextW(w,IDC_RESULT,text);
    if(!nestedOff.empty())SetDlgItemTextW(w,IDC_NESTED_NOTE,nestedOff.c_str());
}
void describe(HWND w,int id){
    const auto o=option(id);
    if(!o || GetWindowLongPtrW(w,DWLP_USER)==id)return; // the mouse moves a lot
    SetWindowLongPtrW(w,DWLP_USER,id);
    std::wstring text=o->hint;
    if(!usable(*o))text=(hooks?L"使えません。本体の処理がこのプラグインの知るものと違うか、別のプラグインが変更しています。\n"
                              :L"この AviUtl2 のバージョンでは使えません。\n")+text;
    SetDlgItemTextW(w,IDC_HINT,text.c_str());
}
// False if the VRAM limit is not a number the user could mean.
bool applyChecks(HWND w){
    std::optional<unsigned> limit; // none lets NestedSceneBoost choose
    if(!IsDlgButtonChecked(w,IDC_NESTED))limit=0;
    else if(GetWindowTextLengthW(GetDlgItem(w,IDC_LIMIT_MB))){
        BOOL valid{};
        limit=GetDlgItemInt(w,IDC_LIMIT_MB,&valid,FALSE);
        if(!valid || !*limit)return false;
    }
    {
        std::scoped_lock lock(gate,figureGate);
        for(auto& o:options)o.chosen=IsDlgButtonChecked(w,o.id)!=0;
        applyOptions();
    }
    bool saved=saveSettings();
    if(nestedOff.empty())saved=nsb::saveCacheLimit(limit) && saved;
    if(!saved)MessageBoxW(w,L"設定を保存できませんでした。プラグインのフォルダーに書き込めるか確認してください。\n変更は今回の起動中だけ有効です。",
                          L"PreviewDirect",MB_OK|MB_ICONWARNING);
    return true;
}
INT_PTR CALLBACK settingsDialog(HWND w,UINT message,WPARAM wp,LPARAM){
    if(message==WM_INITDIALOG){
        for(const auto& o:options)CheckDlgButton(w,o.id,o.chosen);
        const auto limit=nsb::cacheLimitBytes(nsb::cacheIniPath(),false);
        CheckDlgButton(w,IDC_NESTED,!limit || *limit);
        SendDlgItemMessageW(w,IDC_LIMIT_MB,EM_SETLIMITTEXT,7,0);
        if(limit && *limit)SetDlgItemInt(w,IDC_LIMIT_MB,UINT(*limit>>20),FALSE);
        enableChecks(w);
        showResult(w);
        SetDlgItemTextW(w,IDC_HINT,hooks?L"項目にマウスを重ねると説明を表示します。描画がおかしいときは「追加の高速化」を外し、戻しながら原因の項目を探してください。"
                                        :L"この AviUtl2 のバージョンでは使えません。シーンの入れ子だけが働く場合があります。");
        return TRUE;
    }
    if(message==WM_SETCURSOR){ // a disabled control is found this way too
        POINT p{};
        GetCursorPos(&p);ScreenToClient(w,&p);
        if(const auto child=RealChildWindowFromPoint(w,p))describe(w,GetDlgCtrlID(child));
        return FALSE;
    }
    if(message!=WM_COMMAND)return FALSE;
    const int id=LOWORD(wp);
    if(HIWORD(wp)==BN_SETFOCUS)describe(w,id);
    else if(id==IDC_NESTED || option(id))enableChecks(w);
    else if(id==IDC_ALL_ON || id==IDC_ALL_OFF || id==IDC_DEFAULTS){
        for(const auto& o:options)
            if(id==IDC_DEFAULTS)CheckDlgButton(w,o.id,o.initial);
            else if(o.id>=IDC_AHEAD)CheckDlgButton(w,o.id,id==IDC_ALL_ON);
        if(id==IDC_DEFAULTS){CheckDlgButton(w,IDC_NESTED,TRUE);SetDlgItemTextW(w,IDC_LIMIT_MB,L"");}
        enableChecks(w);
    }
    else if(id==IDOK && !applyChecks(w)){
        MessageBoxW(w,L"VRAM の上限には 1 以上の整数を入力してください。空欄にすると自動で決めます。",L"PreviewDirect",MB_OK|MB_ICONWARNING);
        SetFocus(GetDlgItem(w,IDC_LIMIT_MB));
    }
    else if(id==IDOK || id==IDCANCEL)EndDialog(w,id);
    return TRUE;
}
void openSettings(HWND w,HINSTANCE module){
    if(editor && editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT)
        MessageBoxW(w,L"再生または出力を止めてから開いてください。",L"PreviewDirect",MB_OK);
    else DialogBoxW(module,MAKEINTRESOURCEW(IDD_SETTINGS),w,settingsDialog);
}
}
EXTERN_C __declspec(dllexport) DWORD RequiredVersion(){return 2012100;}
EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(){
    static COMMON_PLUGIN_TABLE info{L"PreviewDirect",L"PreviewDirect 0.17.0 プレビュー再生と入れ子シーンの高速化"};
    return &info;
}
EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* handle){nsb::logger=handle;}
EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host){
    editor=host->create_edit_handle();
    loadSettings();
    startNested(); // before the hooks below: it reads the host as built
    const bool installed=editor && install();
    applyOptions();
    if(installed)host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_STATE,nullptr,onState);
    host->register_config_menu(L"PreviewDirect",openSettings);
}
EXTERN_C __declspec(dllexport) void UninitializePlugin(){
    if(updateOriginal)setPollWindow(shortWindow,pollWindow);
    if(nestedOff.empty())nsb::logFallbacks();
    scriptsJit::remove();scriptsLua::remove();
    if(hooks && hooks->close()){delete hooks;hooks=nullptr;}
    models.clear(true);
    if(hooks){
        HMODULE pin{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&readFrame),&pin);
    } else {gpuClock.reset();screen.close();color.reset();queue={};painter={};textPainter={};}
}
