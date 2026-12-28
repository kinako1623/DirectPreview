#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <optional>
#include "quad.h"
#include "pixel.h"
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
// is due, below zero if it is late. period: how often the host would look by itself.
inline double nextLook(std::optional<double> left,double period){
    constexpr double early=0.0005; // also leaves the messages of the window their turn
    return left?std::clamp(*left-early,early,period):0.002;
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
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> size; // of the output
    bool init(ID3D11Device* dev) {
        D3D11_SAMPLER_DESC s{};
        s.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        s.MaxLOD=D3D11_FLOAT32_MAX;
        s.ComparisonFunc=D3D11_COMPARISON_NEVER;
        const D3D11_BUFFER_DESC b{16,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER};
        return SUCCEEDED(dev->CreateVertexShader(quadCode,sizeof quadCode,nullptr,&vs)) &&
            SUCCEEDED(dev->CreatePixelShader(pixelCode,sizeof pixelCode,nullptr,&ps)) &&
            SUCCEEDED(dev->CreateSamplerState(&s,&sampler)) && SUCCEEDED(dev->CreateBuffer(&b,nullptr,&size));
    }
    void draw(ID3D11DeviceContext* dc,ID3D11RenderTargetView* target,ID3D11ShaderResourceView* view,Rect area) {
        D3D11_VIEWPORT vp{float(area.x),float(area.y),float(area.w),float(area.h),0,1};
        dc->RSSetViewports(1,&vp);
        dc->OMSetRenderTargets(1,&target,nullptr);
        dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dc->VSSetShader(vs.Get(),nullptr,0);
        dc->PSSetShader(ps.Get(),nullptr,0);
        dc->PSSetSamplers(0,1,sampler.GetAddressOf());
        const float output[4]{vp.Width,vp.Height};
        dc->UpdateSubresource(size.Get(),0,nullptr,output,0,0);
        dc->PSSetConstantBuffers(0,1,size.GetAddressOf());
        dc->PSSetShaderResources(0,1,&view);
        dc->Draw(3,0);
        ID3D11ShaderResourceView* none{};
        dc->PSSetShaderResources(0,1,&none);
    }
};
struct Frame {
    void* key{};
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
    ComPtr<ID3D11DeviceContext> encoder,screen,commands;
    ComPtr<ID3D11Texture2D> staging;
    Blit scale;
    ComPtr<ID3D11Fence> fence;
    ComPtr<ID3D11DeviceContext4> marker;
    UINT64 pushed{};
    ~Queue(){if(screen)screen->ClearState();}
    bool setBox(Rect box) {
        auto r=storage(box,width,height);
        if(!commands && (UINT(r.w)!=width || UINT(r.h)!=height)){
            if(!scale.init(src.Get()) || FAILED(src->CreateDeferredContext(0,&commands)))return false;
        }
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
        // The player may discard late frames without presenting them.
        if(auto f=find(key))*f={};
    }
    Frame* claim() {
        full=false;
        Frame* empty=nullptr;
        size_t allocated=0;
        for(auto& f:slots) {
            if(!f.key && f.view && (f.w!=storedW || f.h!=storedH))f={};
            if(f.view){
                if(!f.key)return &f;
                allocated+=size_t(f.w)*f.h*4;
            } else empty=&f;
        }
        allocated+=size_t(storedW)*storedH*4;
        if(!empty || allocated>budget){full=true;return nullptr;}
        if(!empty->open(src.Get(),dst.Get(),storedW,storedH)){*empty={};return nullptr;}
        BENCH(peakBytes=std::max(peakBytes,allocated);)
        return empty;
    }
    // Before push(). Taking the keyed mutex flushes the context, which is why it is a step of its own: the GPU is timed after it.
    bool acquire(Frame* f) {
        if(f && f->producer && f->producer->AcquireSync(0,5)==S_OK)return true;
        if(f)*f={};
        return false;
    }
    bool push(Frame* f,void* key,ID3D11Texture2D* rgba) {
        if(!f)return false;
        if(!key || !rgba || f->w!=storedW || f->h!=storedH){*f={};return false;}
        ComPtr<ID3D11CommandList> list;
        if(storedW!=width || storedH!=height){
            ComPtr<ID3D11ShaderResourceView> view;
            if((!f->output && FAILED(src->CreateRenderTargetView(f->write.Get(),nullptr,&f->output))) ||
               FAILED(src->CreateShaderResourceView(rgba,nullptr,&view))){*f={};return false;}
            scale.draw(commands.Get(),f->output.Get(),view.Get(),{0,0,int(storedW),int(storedH)});
            if(FAILED(commands->FinishCommandList(FALSE,&list))){*f={};return false;}
        }
        if(list)encoder->ExecuteCommandList(list.Get(),TRUE);
        else encoder->CopyResource(f->write.Get(),rgba);
        if(marker)marker->Signal(fence.Get(),++pushed); // ReleaseSync submits it with the frame
        if(FAILED(f->producer->ReleaseSync(1))){*f={};return false;}
        f->key=key;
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
    Rect bounds{};
    UINT width{},height{};
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<ID3D11RenderTargetView> target;
    Blit blit;
    ~Screen(){if(child)close();} // the empty one that close() assigns has no window
    void hide(){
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
        child=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TRANSPARENT,L"STATIC",L"",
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
    bool draw(Queue& q,Frame& f,HWND parent,Rect r,Rect area) {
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
        BENCH(timeline.add("picture_wait");)
        if(f.consumer->AcquireSync(1,50)!=S_OK)return false;
        BENCH(timeline.add("picture_ready");)
        if(area.w!=r.w || area.h!=r.h){
            constexpr float black[]{0,0,0,1};
            dc->ClearRenderTargetView(target.Get(),black);
        }
        blit.draw(dc,target.Get(),f.view.Get(),area);
        if(FAILED(f.consumer->ReleaseSync(0)))return false;
        BENCH(timeline.add("present_begin");)
        if(FAILED(chain->Present(0,0)))return false;
        BENCH(timeline.add("present_end");)
        if(!IsWindowVisible(child) || memcmp(&r,&bounds,sizeof r)){
            if(!SetWindowPos(child,HWND_TOP,r.x,r.y,r.w,r.h,SWP_NOACTIVATE|SWP_SHOWWINDOW))return false;
            bounds=r;
        }
        f.key=nullptr;
        return true;
    }
};
}
