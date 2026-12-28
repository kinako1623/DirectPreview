#pragma once
#include "state.h"
namespace {
using Shader=host::Layout<See<0x1f0da0,0xb0>>; // of the color pass, in the service
using Worker=host::Layout<See<0x29a590,0x220>>;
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
       task->number<*reinterpret_cast<const int*>(task->worker+Worker::at<0x220>()))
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
using Shown=host::Layout<See<0x830e0,0x28>>;
Picture& shownPicture(void* image){return *reinterpret_cast<Picture*>(static_cast<BYTE*>(image)+Shown::at<0x28>());}
bool matchesPicture(void* image,UINT w,UINT h){
    const auto& p=shownPicture(image);
    return p.w()==w && p.h()==h && p.stride()>=w*4 && p.format()==DXGI_FORMAT_R8G8B8A8_UNORM && p.data();
}
struct MappedPicture {
    Picture* view{};
    UINT stride{};
    preview::ComPtr<ID3D11DeviceContext> context;
    preview::ComPtr<ID3D11Texture2D> staging;
    bool open(void* image,preview::Frame& f){
        auto& p=shownPicture(image);
        if(p.data() || p.w() || p.h() || p.format()!=DXGI_FORMAT_R8G8B8A8_UNORM)return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(!queue.mapOriginal(f,m))return false;
        context=queue.screen;staging=queue.staging;
        // Borrow only the pixel view during the synchronous bitmap upload. Keep the host's mutex.
        view=&p;stride=p.stride();
        p.w()=f.w;p.h()=f.h;p.stride()=m.RowPitch;p.data()=m.pData;
        f.key=nullptr;
        return true;
    }
    ~MappedPicture(){
        if(view){
            view->w()=view->h()=0;view->stride()=stride;view->data()=nullptr;
            context->Unmap(staging.Get(),0);
        }
    }
};
// Mirror the RGBA8 destination used by the checked host build. The shader and
// viewport setup stay in AviUtl2, only its staging texture and Map are omitted.
struct alignas(32) ColorTarget {
    BYTE memory[0x400]{}; // 208 bytes when last seen
    Target* operator->(){return reinterpret_cast<Target*>(memory);}
    ColorTarget(void* service){
        auto& t=*this;
        t->service()=service;t->format()=DXGI_FORMAT_R8G8B8A8_UNORM;t->samples()=1;
    }
    ~ColorTarget(){reinterpret_cast<void(*)(void*)>(const_cast<uint8_t*>(host::at<0x1f2880>()))(memory);}
};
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
bool send(void* out,Target* src) {
    using namespace preview;
    if(!src->texture())return false;
    UINT w=src->w(),h=src->h();
    ComPtr<ID3D11Device> device;
    src->texture()->GetDevice(&device);
    ComPtr<ID3D11ShaderResourceView> original;
    D3D11_TEXTURE2D_DESC d{};
    src->texture()->GetDesc(&d);
    if(d.SampleDesc.Count!=1 || d.ArraySize!=1 || d.Width!=w || d.Height!=h ||
       FAILED(device->CreateShaderResourceView(src->texture(),nullptr,&original)))return false;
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
    if(!color || (*color)->service()!=src->service() || (*color)->w()!=w || (*color)->h()!=h){
        auto& buffer=color.emplace(src->service());
        reinterpret_cast<void(*)(void*,UINT,UINT)>(host::at<0x1f2a70>())(buffer.memory,w,h);
        if(!buffer->texture()){color.reset();if(gpuClock)gpuClock->end();*frame={};return false;}
    }
    auto shader=*static_cast<unsigned char**>(out)+Shader::at<0xb0>();
    reinterpret_cast<void(*)(void*,void*,ID3D11ShaderResourceView*,int)>(host::at<0x1f21f0>())(shader,color->memory,original.Get(),0);
    const bool pushed=queue.push(frame,out,(*color)->texture());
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
// The host reads a picture under its playback lock, which the UI thread needs as well, so wait once it is released.
using QueuePicture=void(*)(void*,int,Target*);
QueuePicture queueOriginal{};
preview::Mark earlier; // of the render thread
using Playback=host::Layout<See<0x28ba70,0x370>,See<0x28ba70,0x3a9>>;
bool shownAgain=false; // of the render thread: the host keeps these pictures for the next round, so it needs their pixels
void queuePicture(void* self,int number,Target* src){
    const auto player=*static_cast<BYTE**>(self);
    playerKind=field<int>(player,Playback::at<0x370>());
    shownAgain=field<BYTE>(player,Playback::at<0x3a9>());
    queueOriginal(self,number,src);
    std::exchange(earlier,{}).wait();
}
int frameNumber(const void* image){int n;memcpy(&n,static_cast<const BYTE*>(image)-8,sizeof n);return n;} // for the benchmark
uintptr_t readFrame(void* out,Target* src) {
    if(_ReturnAddress()!=host::at<0x28ba35>() || !src)return readOriginal(out,src);
    auto start=Clock::now();
    const auto c0=threadCycles();
    const int number=preview::timeline.on?frameNumber(out):-1;
    preview::timeline.add("read_begin",number);
    preview::commands.frame();
    bool gpu=false;
    {
        std::scoped_lock lock(gate,figureGate);
        queue.forget(out);
        if(direct && !shownAgain && !bench.verify && (fitted() || (!layoutKnown && preload)) && !failed){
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
    uintptr_t ret=gpu?0:readOriginal(out,src);
    preview::timeline.add("read_end",number,gpu);
#ifdef PREVIEW_PIXEL_CHECK
    if(bench.verify && !gpu && matchesPicture(out,src->w(),src->h())){
        const int at=frameNumber(out);
        auto& p=shownPicture(out);
        if(at>=0 && at<240 && at%20==0){
            std::ofstream frame(csv.parent_path()/("check-"+std::to_string(int(gpuFigures.load()))+"-"+std::to_string(at)+".rgba"),std::ios::binary);
            for(UINT y=0;y<p.h();y++)frame.write(static_cast<char*>(p.data())+size_t(p.stride())*y,p.w()*4);
        }
    }
#endif
    double cost=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    const auto cycles=threadCycles()-c0;
    std::lock_guard lock(gate);
    stats.readCycles+=cycles;
    if(!stats.requests){
        stats.start=start;
        preload=!gpu && direct && last.zoom==0 && matchesPicture(out,src->w(),src->h());
    }
    stats.requests++;
    stats.ms+=cost;
    if(gpu)++stats.sent;
    else stats.bytes+=uint64_t(src->w())*src->h()*4;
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
        panelKind=playerKind;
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
}
