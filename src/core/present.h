#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include "quad.h"
#include "pixel.h"
#include "samePixel.h"
#include "host_state.h"
#include "trace.h"

namespace preview {
using Microsoft::WRL::ComPtr;
struct Rect { int x,y,w,h; };
inline Rect fit(Rect r,UINT w,UINT h){
    if(!w || !h || r.w<1 || r.h<1)return {};
    auto scale=std::min(double(r.w)/w,double(r.h)/h);
    int width=std::max(1,int(std::lround(w*scale)));
    int height=std::max(1,int(std::lround(h*scale)));
    return {r.x+(r.w-width)/2,r.y+(r.h-height)/2,width,height};
}
inline Rect storage(Rect box,UINT w,UINT h){
    auto r=fit(box,w,h);
    if(r.w<=0 || r.h<=0 || (UINT(r.w)>=w && UINT(r.h)>=h))return {0,0,int(w),int(h)};
    return {0,0,r.w,r.h};
}
inline Rect viewport(Rect box,UINT sourceW,UINT sourceH,UINT frameW,UINT frameH){
    // Older, smaller frames can't recover detail after the user enlarges the panel.
    if((frameW<sourceW || frameH<sourceH) && (UINT(box.w)>frameW || UINT(box.h)>frameH)){
        int w=std::min(box.w,int(frameW)),h=std::min(box.h,int(frameH));
        return {(box.w-w)/2,(box.h-h)/2,w,h};
    }
    return {0,0,box.w,box.h};
}
// Seconds until the UI thread looks at the pictures again, once it has shown what was due. left: until the next picture
// is due, below zero if it is late. period: how often the host would look by itself. unfinished: the GPU still draws the one
// that was due.
inline double nextLook(std::optional<double> left,double period,bool unfinished=false){
    constexpr double early=0.0005; // also leaves the messages of the window their turn
    return unfinished?early:left?std::clamp(*left-early,early,period):0.002;
}
// The host sets its clock to the start of the playback when enough pictures are there. When the sound breaks off, it
// takes the time at which the sound starts again for such a start, and the clock leaps ahead by up to a second.
struct StartGate {
    bool started=false;
    double last=0;
    bool hold(double clock,double start){
        if(clock<last)started=false; // looped
        last=clock;
        if(clock>=start)started=true;
        return started && clock<start;
    }
};
// How many pictures' worth of sound go into one buffer, for the 64 that XAudio2 takes to last two seconds.
inline size_t soundPieces(double fps,double speed){return size_t(std::clamp(std::ceil(fps*speed*2/64),1.,64.));}
struct Blit {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps,same; // to make a picture smaller, or not
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> size; // what the shader has to know of the sizes
    bool init(ID3D11Device* dev) {
        D3D11_SAMPLER_DESC s{};
        s.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        s.MaxLOD=D3D11_FLOAT32_MAX;
        s.ComparisonFunc=D3D11_COMPARISON_NEVER;
        const D3D11_BUFFER_DESC b{32,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER};
        return SUCCEEDED(dev->CreateVertexShader(quadCode,sizeof quadCode,nullptr,&vs)) &&
            SUCCEEDED(dev->CreatePixelShader(pixelCode,sizeof pixelCode,nullptr,&ps)) &&
            SUCCEEDED(dev->CreatePixelShader(samePixelCode,sizeof samePixelCode,nullptr,&same)) &&
            SUCCEEDED(dev->CreateSamplerState(&s,&sampler)) && SUCCEEDED(dev->CreateBuffer(&b,nullptr,&size));
    }
    // w, h: the size of the picture behind view.
    void draw(ID3D11DeviceContext* dc,ID3D11RenderTargetView* target,ID3D11ShaderResourceView* view,UINT w,UINT h,Rect area) {
        D3D11_VIEWPORT vp{float(area.x),float(area.y),float(area.w),float(area.h),0,1};
        dc->RSSetViewports(1,&vp);
        dc->OMSetRenderTargets(1,&target,nullptr);
        dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dc->VSSetShader(vs.Get(),nullptr,0);
        dc->PSSetShader((vp.Width>=w && vp.Height>=h?same:ps).Get(),nullptr,0);
        dc->PSSetSamplers(15,1,sampler.GetAddressOf());
        const float sizes[]{w/vp.Width,h/vp.Height,1.f/w,1.f/h,float(w),float(h),vp.Width/w,vp.Height/h}; // see present.hlsl
        dc->UpdateSubresource(size.Get(),0,nullptr,sizes,0,0);
        dc->PSSetConstantBuffers(13,1,size.GetAddressOf());
        dc->PSSetShaderResources(0,1,&view);
        dc->Draw(3,0);
        ID3D11ShaderResourceView* none{};
        dc->PSSetShaderResources(0,1,&none);
    }
};
// The view of the texture it was last asked for. The view keeps the texture, so no other can get its address.
struct LastView {
    ComPtr<ID3D11ShaderResourceView> view;
    ID3D11Texture2D* of{};
    ID3D11ShaderResourceView* get(ID3D11Device* dev,ID3D11Texture2D* t){
        if(t==of)return view.Get();
        of=nullptr;
        if(FAILED(dev->CreateShaderResourceView(t,nullptr,view.ReleaseAndGetAddressOf())))return nullptr;
        of=t;
        return view.Get();
    }
};
struct Frame {
    void* key{};
    bool skipped=false; // was never shown, so its lock still waits for the reader
    bool held=false;    // its lock was taken ahead
    UINT64 pushed{};    // which frame it was in last
    UINT w{},h{};
    ComPtr<ID3D11Texture2D> write,read;
    ComPtr<IDXGIKeyedMutex> producer,consumer;
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<ID3D11RenderTargetView> output;
    bool open(ID3D11Device* src,ID3D11Device* dst,UINT width,UINT height) {
        w=width;h=height;
        D3D11_TEXTURE2D_DESC d{w,h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET,0,D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX};
        ComPtr<IDXGIResource> resource;
        HANDLE handle{};
        return SUCCEEDED(src->CreateTexture2D(&d,nullptr,&write)) &&
            SUCCEEDED(write.As(&resource)) && SUCCEEDED(resource->GetSharedHandle(&handle)) &&
            SUCCEEDED(dst->OpenSharedResource(handle,IID_PPV_ARGS(&read))) &&
            SUCCEEDED(write.As(&producer)) && SUCCEEDED(read.As(&consumer)) &&
            SUCCEEDED(dst->CreateShaderResourceView(read.Get(),nullptr,&view));
    }
};
// A point in the work of the GPU. Without support for fences it counts as passed.
struct Mark {
    ComPtr<ID3D11Fence> fence;
    UINT64 value{};
    bool passed() const {return !fence || fence->GetCompletedValue()>=value;}
    // For one thread only. Gives up after a second, like when the GPU hangs.
    void wait() const {
        static const HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        const auto end=GetTickCount64()+1000;
        while(!passed()){
            const auto now=GetTickCount64();
            // An earlier wait that gave up may still set the event, so look again.
            if(now>=end || FAILED(fence->SetEventOnCompletion(value,event)))return;
            WaitForSingleObject(event,DWORD(end-now));
        }
    }
};
struct Queue {
    static constexpr size_t budget=512ull*1024*1024;
    std::array<Frame,256> slots{}; // the host draws half a second ahead, or as long as the user sets
    UINT width{},height{},storedW{},storedH{};
    BENCH(size_t peakBytes{};)
    bool full{};
    ComPtr<ID3D11Device> src,dst;
    ComPtr<ID3D11DeviceContext> encoder,screen;
    ComPtr<ID3D11Texture2D> staging;
    Blit scale;
    LastView picture;
    ComPtr<ID3D11Fence> fence;
    ComPtr<ID3D11DeviceContext4> marker;
    UINT64 pushed{};
    ~Queue(){if(screen)screen->ClearState();}
    bool setBox(Rect box) {
        auto r=storage(box,width,height);
        if(!scale.size && (UINT(r.w)!=width || UINT(r.h)!=height) && !scale.init(src.Get()))return false;
        storedW=r.w;storedH=r.h;
        return true;
    }
    bool init(ID3D11Device* dev,UINT w,UINT h,Rect box={}) {
        if(!w || !h)return false;
        if(dst)return src.Get()==dev && width==w && height==h && setBox(box);
        ComPtr<IDXGIDevice> dx;
        ComPtr<IDXGIAdapter> adapter;
        if(FAILED(dev->QueryInterface(IID_PPV_ARGS(&dx))) || FAILED(dx->GetAdapter(&adapter)))return false;
        if(FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,&dst,nullptr,&screen)))return false;
        dev->GetImmediateContext(&encoder);
        src=dev;width=w;height=h;
        storedW=w;storedH=h;
        ComPtr<ID3D11Device5> dev5;
        if(FAILED(dev->QueryInterface(IID_PPV_ARGS(&dev5))) || FAILED(encoder.As(&marker)) ||
           FAILED(dev5->CreateFence(0,D3D11_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)))){fence.Reset();marker.Reset();}
        return setBox(box);
    }
    Frame* find(void* key) {
        if(!key)return nullptr;
        for(auto& f:slots)if(f.key==key)return &f;
        return nullptr;
    }
    void forget(void* key) {
        // The player may discard late frames without presenting them. Making another texture takes longer than using it again.
        if(auto f=find(key)){f->key=nullptr;f->skipped=true;}
    }
    // No picture goes through here until the panel can take one again.
    void dropFree(){for(auto& f:slots)if(!f.key)f={};}
    Frame* claim() {
        full=false;
        Frame *empty=nullptr,*free=nullptr;
        size_t allocated=0;
        for(auto& f:slots) {
            if(!f.key && f.view && (f.w!=storedW || f.h!=storedH))f={};
            if(f.view){
                if(f.held)return &f;
                if(!f.key && (!free || f.pushed<free->pushed))free=&f; // the GPU is done with it for the longest time
                allocated+=size_t(f.w)*f.h*4;
            } else empty=&f;
        }
        if(free)return free;
        allocated+=size_t(storedW)*storedH*4;
        if(!empty || allocated>budget){full=true;return nullptr;}
        if(!empty->open(src.Get(),dst.Get(),storedW,storedH)){*empty={};return nullptr;}
        BENCH(peakBytes=std::max(peakBytes,allocated);)
        return empty;
    }
    // Before push(). Taking the keyed mutex flushes the context, which is why it is a step of its own: the GPU is timed after it.
    bool acquire(Frame* f) {
        if(!f)return false;
        if(std::exchange(f->held,false) || take(*f,5))return true;
        *f={};
        return false;
    }
    static bool take(Frame& f,DWORD ms) {
        if(!f.producer || f.producer->AcquireSync(f.skipped?1:0,ms)!=S_OK)return false;
        f.skipped=false;
        return true;
    }
    bool push(Frame* f,void* key,ID3D11Texture2D* rgba) {
        if(!f)return false;
        if(!key || !rgba || f->w!=storedW || f->h!=storedH){*f={};return false;}
        if(storedW!=width || storedH!=height){
            const auto view=picture.get(src.Get(),rgba);
            if(!view || (!f->output && FAILED(src->CreateRenderTargetView(f->write.Get(),nullptr,&f->output)))){*f={};return false;}
            HostState keep(encoder.Get(),true);
            encoder->RSSetState(nullptr);
            encoder->OMSetBlendState(nullptr,nullptr,~0u);
            scale.draw(encoder.Get(),f->output.Get(),view,width,height,{0,0,int(storedW),int(storedH)});
        }
        else encoder->CopyResource(f->write.Get(),rgba);
        ++pushed;
        // ReleaseSync submits it with the frame. Without it everybody would wait for a value that never comes.
        if(marker && FAILED(marker->Signal(fence.Get(),pushed))){fence.Reset();marker.Reset();}
        if(FAILED(f->producer->ReleaseSync(1))){*f={};return false;}
        f->key=key;
        f->pushed=pushed;
        // Take the next one while there is nothing to flush. At the end of a frame it costs as much as all else here.
        if(const auto next=claim())next->held=take(*next,0);
        return true;
    }
    // The end of the frame that many before the last one pushed.
    Mark before(UINT64 frames) const {return pushed>frames?Mark{fence,pushed-frames}:Mark{};}
    bool mapOriginal(Frame& f,D3D11_MAPPED_SUBRESOURCE& m) {
        if(f.w!=width || f.h!=height)return false;
        if(!staging){
            D3D11_TEXTURE2D_DESC d{width,height,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},
                D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ};
            if(FAILED(dst->CreateTexture2D(&d,nullptr,&staging)))return false;
        }
        if(f.consumer->AcquireSync(1,50)!=S_OK)return false;
        screen->CopyResource(staging.Get(),f.read.Get());
        if(FAILED(f.consumer->ReleaseSync(0)))return false;
        return SUCCEEDED(screen->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));
    }
};
struct Screen {
    HWND child{};
    Rect bounds{},place{};
    UINT width{},height{};
    Mark finished;    // of the picture that present() has yet to show
    bool waits=false; // whether there is one
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11Texture2D> copied; // from the memory of the CPU
    LastView copiedView;
    Blit blit;
    ~Screen(){if(child)close();} // the empty one that close() assigns has no window
    void hide(){
        waits=false;
        if(child && IsWindow(child))ShowWindow(child,SW_HIDE); // now, or it would hide the next frame
    }
    void close(){
        auto window=child;
        *this={};
        if(window && IsWindow(window)){
            if(GetWindowThreadProcessId(window,nullptr)==GetCurrentThreadId())DestroyWindow(window);
            else PostMessageW(window,WM_CLOSE,0,0);
        }
    }
    bool init(HWND parent,ID3D11Device* dev,Rect r) {
        if(GetWindowThreadProcessId(parent,nullptr)!=GetCurrentThreadId())return false;
        ComPtr<IDXGIDevice> dx;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if(FAILED(dev->QueryInterface(IID_PPV_ARGS(&dx)))||FAILED(dx->GetAdapter(&adapter))||
           FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))return false;
        if(!blit.init(dev))return false;
        // Without a brush. A window that paints its background shows that until the picture is there, and a STATIC one is nearly white.
        static constexpr wchar_t type[]=L"DirectPreviewScreen";
        WNDCLASSW c{};
        c.lpfnWndProc=DefWindowProcW;c.hInstance=GetModuleHandleW(nullptr);c.lpszClassName=type;
        RegisterClassW(&c); // fails from the second time on, which is fine
        child=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TRANSPARENT,type,L"",
            WS_CHILD|WS_DISABLED|WS_CLIPSIBLINGS, r.x,r.y,r.w,r.h,parent,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!child)return false;
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width=r.w;d.Height=r.h;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;
        d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.BufferCount=3; // with two, Present waits for the monitor
        d.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.Scaling=DXGI_SCALING_STRETCH;
        if(FAILED(factory->CreateSwapChainForHwnd(dev,child,&d,nullptr,nullptr,&chain)))return false;
        width=r.w;height=r.h;
        return true;
    }
    // Makes the window and its target ready for a picture of this size.
    bool prepare(Queue& q,HWND parent,Rect r) {
        if(waits && !present())return false;
        auto dc=q.screen.Get();
        if(!chain){
            close(); // a failed attempt may have left its window behind
            if(!init(parent,q.dst.Get(),r))return false;
        }
        if(!IsWindow(child) || GetParent(child)!=parent)return false;
        if(width!=UINT(r.w) || height!=UINT(r.h)) {
            dc->OMSetRenderTargets(0,nullptr,nullptr);
            target.Reset();
            if(FAILED(chain->ResizeBuffers(0,r.w,r.h,DXGI_FORMAT_UNKNOWN,0)))return false;
            width=r.w;height=r.h;
        }
        if(!target){
            ComPtr<ID3D11Texture2D> back;
            if(FAILED(chain->GetBuffer(0,IID_PPV_ARGS(&back))) ||
               FAILED(q.dst->CreateRenderTargetView(back.Get(),nullptr,&target)))return false;
        }
        return true;
    }
    // Draws it to the window. Call present() when the GPU has finished it, because Present() keeps the thread until then.
    bool draw(Queue& q,Frame& f,HWND parent,Rect r,Rect area) {
        if(!prepare(q,parent,r))return false;
        const auto dc=q.screen.Get();
        BENCH(timeline.add("picture_wait");)
        if(f.consumer->AcquireSync(1,50)!=S_OK)return false;
        BENCH(timeline.add("picture_ready");)
        if(area.w!=r.w || area.h!=r.h){
            constexpr float black[]{0,0,0,1};
            dc->ClearRenderTargetView(target.Get(),black);
        }
        blit.draw(dc,target.Get(),f.view.Get(),f.w,f.h,area);
        if(FAILED(f.consumer->ReleaseSync(0)))return false;
        f.key=nullptr;
        place=r;
        finished={q.fence,f.pushed};
        waits=true;
        return true;
    }
    // The same for a picture in the memory of the CPU, in RGBA8.
    bool draw(Queue& q,const void* pixels,UINT stride,UINT w,UINT h,HWND parent,Rect r) {
        if(!prepare(q,parent,r))return false;
        D3D11_TEXTURE2D_DESC d{};
        if(copied)copied->GetDesc(&d);
        if(d.Width!=w || d.Height!=h){
            d={w,h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
            if(FAILED(q.dst->CreateTexture2D(&d,nullptr,copied.ReleaseAndGetAddressOf())))return false;
        }
        const auto view=copiedView.get(q.dst.Get(),copied.Get());
        if(!view)return false;
        q.screen->UpdateSubresource(copied.Get(),0,nullptr,pixels,stride,0);
        blit.draw(q.screen.Get(),target.Get(),view,w,h,{0,0,r.w,r.h});
        place=r;
        finished={};
        waits=true;
        return true;
    }
    bool present(){
        waits=false;
        BENCH(timeline.add("present_begin");)
        if(FAILED(chain->Present(0,0)))return false;
        BENCH(timeline.add("present_end");)
        if(!IsWindowVisible(child) || memcmp(&place,&bounds,sizeof place)){
            if(!SetWindowPos(child,HWND_TOP,place.x,place.y,place.w,place.h,SWP_NOACTIVATE|SWP_SHOWWINDOW))return false;
            bounds=place;
        }
        return true;
    }
};
}
