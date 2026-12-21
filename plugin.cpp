#include "present.h"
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
std::mutex gate;
preview::Queue queue;
preview::Screen screen;
bool ready=false,failed=false,layoutKnown=false,preload=false;
int failure=0;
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
struct Counts {
    uint64_t requests=0,scaled=0,displayed=0,bytes=0;
    UINT storedW=0,storedH=0,resizes=0,centered=0;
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
    if(!queue.init(device.Get(),w,h,ready?last.box:Rect{}))return false;
    auto frame=queue.claim();
    if(!frame)return false;
    auto host=const_cast<uint8_t*>(base);
    // The color pass and queue copy share one immediate context, so the next pass can reuse the target.
    if(!color || color->service!=src->service || color->w!=w || color->h!=h){
        auto& buffer=color.emplace();
        buffer.service=src->service;
        reinterpret_cast<void(*)(void*,UINT,UINT)>(host+0x1f2a70)(&buffer,w,h);
        if(!buffer.rgba){color.reset();return false;}
    }
    auto shader=*static_cast<unsigned char**>(out)+0xb0;
    reinterpret_cast<void(*)(void*,void*,ID3D11ShaderResourceView*,int)>(host+0x1f21f0)(shader,&*color,original.Get(),0);
    if(!queue.push(frame,out,color->rgba))return false;
    if(ready){
        if(stats.storedW && (stats.storedW!=frame->w || stats.storedH!=frame->h))++stats.resizes;
        stats.storedW=frame->w;stats.storedH=frame->h;
        if(frame->w<w || frame->h<h)++stats.scaled;
    }
    return true;
}
uintptr_t readFrame(void* out,Source* src) {
    if(_ReturnAddress()!=base+0x28ba35 || !src)return readOriginal(out,src);
    auto start=Clock::now();
    bool gpu=false;
    {
        std::lock_guard lock(gate);
        queue.forget(out);
        if(direct && (ready || (!layoutKnown && preload)) && !failed){
            try{gpu=send(out,src);}catch(...){gpu=false;}
            if(!gpu && ready && !queue.full){failed=true;failure=2;}
            if(!gpu)preload=false;
        }
    }
    uintptr_t ret=gpu?0:readOriginal(out,src);
    double cost=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    std::lock_guard lock(gate);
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
        last=layout(target);
        layoutKnown=true;
        ready=last.valid();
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
            else if(!shown){*f={};failed=true;failure=3;++stats.missed;}
            else ++stats.presented;
        }
        if(!shown && screen.child)screen.hide();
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
void onState(void*) {
    bool playing=editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_PLAY;
    std::lock_guard lock(gate);
    watching=playing;
    if(!playing && stats.requests) {
        previous=stats;
        if(!csv.empty()) {
            std::ofstream f(csv,std::ios::app);
            f<<direct.load()<<','<<stats.requests<<','<<stats.scaled<<','<<stats.displayed<<','<<stats.fps()
             <<','<<stats.bytes<<','<<stats.ms<<','<<stats.sent<<','<<stats.presented<<','<<stats.missed<<','<<failure
             <<','<<last.box.x<<','<<last.box.y<<','<<last.box.w<<','<<last.box.h<<','<<last.zoom<<','<<ready
             <<','<<stats.storedW<<','<<stats.storedH<<','<<stats.mapped<<','<<queue.peakBytes<<','<<stats.startupMs()
             <<','<<stats.resizes<<','<<stats.centered<<'\n';
        }
    }
    if(!playing){
        screen.close();color.reset();queue={};ready=failed=layoutKnown=preload=false;failure=0;stats={};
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
    if(fs::is_regular_file(folder/L"PreviewBench.flag"))csv=folder/L"viewport.csv";
    auto g=std::make_unique<avihook::Group>();
    g->add("48 89 5C 24 18 55 56 57 48 83 EC 50 48 8B 05 3D B4 37 00 48 33 C4 48 89 44 24 48",readFrame,readOriginal);
    g->add("48 89 5C 24 18 55 56 57 48 81 EC 90 00 00 00 48 8B 05 9A 8F 4E 00",displayFrame,displayOriginal);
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
    if(choice==IDYES||choice==IDNO)direct=choice==IDYES;
}
}
EXTERN_C __declspec(dllexport) DWORD RequiredVersion(){return 2012200;}
EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(){
    static COMMON_PLUGIN_TABLE info{L"PreviewDirect",L"PreviewDirect 0.4.0 Direct3D 11 プレビュー表示"};
    return &info;
}
EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host){
    editor=host->create_edit_handle();
    if(editor && install())host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_STATE,nullptr,onState);
    host->register_config_menu(L"PreviewDirect 映像表示",displayMode);
}
EXTERN_C __declspec(dllexport) void UninitializePlugin(){
    if(hooks && hooks->close()){delete hooks;hooks=nullptr;}
    if(hooks){
        HMODULE pin{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&readFrame),&pin);
    } else {screen.close();color.reset();queue={};}
}
