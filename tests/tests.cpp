#include "present.h"
#include "figures.h"
#include "text.h"
#include "tags.h"
#include "models.h"
#include "rectangles.h"
#include "visibility.h"
#include "shaders.h"
#include <d3dcompiler.h>
#pragma comment(lib,"d3dcompiler")
// These are above core, so they are named by their folders. Each build in turn takes the place of the running host, so that the parts can be asked whether they find what they declare.
alignas(4096) static BYTE running[16<<20];
#define GetModuleHandleW(name) reinterpret_cast<HMODULE>(running)
#include "../src/host/host.h"
#undef GetModuleHandleW
#include "../src/features/display/display.hooks.h"
#include "../src/features/drawing/drawing.hooks.h"
#include "../src/features/meshes/meshes.hooks.h"
#include "../src/features/pictures/pictures.hooks.h"
#include "../src/features/pictures/scene.hooks.h"
#include "../src/features/scripts/script_cache.h"
#include <array>
#include <filesystem>
#include <dwrite.h>
#include <random>
#include <regex>
#include <DirectXPackedVector.h>
#include <cassert>
#include <cstdio>
#include <vector>
using namespace preview;
bool sent(Queue& q,Frame* f,void* key,ID3D11Texture2D* picture){return q.acquire(f) && q.push(f,key,picture);}
void testQueue(ID3D11Device* dev){
    auto r=fit({10,4,640,480},1920,1080);
    assert(r.x==10 && r.y==64 && r.w==640 && r.h==360);
    assert(fit({0,0,10,0},1280,720).w==0);
    Queue q;
    assert(q.init(dev,320,240));
    assert(!q.find(nullptr) && q.storedW==320 && q.storedH==240);
    D3D11_TEXTURE2D_DESC d{320,240,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture2D> src,stage;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&src)));
    d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    assert(SUCCEEDED(q.dst->CreateTexture2D(&d,nullptr,&stage)));
    std::vector<UINT> input(320*240);
    int keys[4]{};
    const auto show=[&](void* key){
        auto f=q.find(key);
        assert(f && f->consumer->AcquireSync(1,500)==S_OK);
        q.screen->CopyResource(stage.Get(),f->read.Get());
        assert(SUCCEEDED(f->consumer->ReleaseSync(0)));f->key=nullptr;
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(q.screen->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
        for(UINT y=0;y<240;y++)assert(!memcmp(input.data()+320*y,static_cast<BYTE*>(m.pData)+m.RowPitch*y,320*4));
        q.screen->Unmap(stage.Get(),0);
        assert(!q.find(key));
    };
    for(UINT pass=0;pass<12;++pass){
        auto key=&keys[pass%4];
        for(UINT j=0;j<input.size();j++)input[j]=0xff000000|(j+pass*100000);
        q.encoder->UpdateSubresource(src.Get(),0,nullptr,input.data(),320*4,0);
        q.forget(key);
        assert(sent(q,q.claim(),key,src.Get()));
        if(pass==1)continue;
        show(key);
    }
    // Frames that are discarded unseen leave their textures to the next ones.
    for(int pass=0;pass<6;pass++){
        for(auto& p:input)p+=1;
        q.encoder->UpdateSubresource(src.Get(),0,nullptr,input.data(),320*4,0);
        for(auto key:{keys,keys+1,keys+2}){q.forget(key);assert(sent(q,q.claim(),key,src.Get()));}
    }
    assert(std::count_if(q.slots.begin(),q.slots.end(),[](auto& f){return f.view!=nullptr;})==4); // and the one taken ahead
    for(auto key:{keys,keys+1,keys+2})show(key);
    puts("PASS: separate D3D11 devices, shared RGBA, skipped frame, reuse and fit");
    q.dropFree();
    assert(std::none_of(q.slots.begin(),q.slots.end(),[](auto& f){return f.view!=nullptr;}));
    q.forget(keys);
    assert(sent(q,q.claim(),keys,src.Get()));
    q.dropFree(); // but not what the host is still going to show
    show(keys);
    assert(q.fence && q.pushed==31 && !q.before(31).fence && Mark{}.passed());
    for(UINT64 behind:{1,0}){
        const auto mark=q.before(behind);
        assert(mark.fence && mark.value==31-behind);
        mark.wait();
        assert(mark.passed());
    }
    const auto start=GetTickCount64();
    Mark never{q.fence,100};
    never.wait();
    assert(!never.passed() && GetTickCount64()-start>=900 && GetTickCount64()-start<3000);
    puts("PASS: waiting for an earlier frame, and giving up on one that never ends");
    Queue large;
    assert(large.init(dev,3840,2160));
    assert(large.storedW==3840 && large.storedH==2160);
    d.Width=3840;d.Height=2160;d.Usage=D3D11_USAGE_DEFAULT;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE;d.CPUAccessFlags=0;
    input.assign(3840*2160,0xff3281c9);
    D3D11_SUBRESOURCE_DATA data{input.data(),4*3840,0};
    assert(SUCCEEDED(dev->CreateTexture2D(&d,&data,&src)));
    auto early=large.claim();
    assert(sent(large,early,keys+1,src.Get()));
    assert(large.init(dev,3840,2160,{0,0,640,480}));
    assert(large.storedW==640 && large.storedH==360);
    assert(sent(large,large.claim(),keys,src.Get()));
    BENCH(assert(large.peakBytes==3840*2160*4*2);) // the one taken ahead was let go before there was a small one
    D3D11_MAPPED_SUBRESOURCE earlyMap{};
    assert(large.mapOriginal(*early,earlyMap));
    for(UINT y=0;y<2160;y++)assert(!memcmp(input.data(),static_cast<BYTE*>(earlyMap.pData)+earlyMap.RowPitch*y,3840*4));
    large.screen->Unmap(large.staging.Get(),0);
    early->key=nullptr;
    assert(!large.mapOriginal(*large.find(keys),earlyMap));
    assert(large.claim()->w==640);
    puts("PASS: prebuffer, layout switch, original-size fallback");
    auto frame=large.find(keys);
    assert(frame && frame->consumer->AcquireSync(1,500)==S_OK);
    d.Width=640;d.Height=360;d.Usage=D3D11_USAGE_STAGING;
    d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    assert(SUCCEEDED(large.dst->CreateTexture2D(&d,nullptr,&stage)));
    large.screen->CopyResource(stage.Get(),frame->read.Get());
    assert(SUCCEEDED(frame->consumer->ReleaseSync(0)));
    D3D11_MAPPED_SUBRESOURCE m{};
    assert(SUCCEEDED(large.screen->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
    for(UINT y=0;y<360;y++)assert(!memcmp(input.data(),static_cast<BYTE*>(m.pData)+m.RowPitch*y,640*4));
    large.screen->Unmap(stage.Get(),0);
    puts("PASS: 4K to fitted shared preview on GPU");
}
void testResize(ID3D11Device* dev){
    Queue q;
    constexpr UINT w=1920,h=1080;
    int keys[5]{};
    std::vector<UINT> pixels(w*h);
    for(UINT y=0;y<h;y++)for(UINT x=0;x<w;x++)pixels[y*w+x]=(x%3==0)?0xffffffff:0xff000000;
    D3D11_TEXTURE2D_DESC d{w,h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    D3D11_SUBRESOURCE_DATA data{pixels.data(),4*w,0};
    ComPtr<ID3D11Texture2D> src,stage;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,&data,&src)));
    auto enqueue=[&](int k,int bw,int bh,UINT expectedW,UINT expectedH){
        assert(q.init(dev,w,h,{17,9,bw,bh}));
        auto f=q.claim();
        assert(f && f->w==expectedW && f->h==expectedH);
        assert(sent(q,f,&keys[k],src.Get()));
        return f;
    };
    auto a=enqueue(0,640,480,640,360);
    auto b=enqueue(1,1600,900,1600,900);
    auto c=enqueue(2,737,403,716,403);
    auto orig=enqueue(3,3840,2160,w,h);
    auto e=enqueue(4,1280,720,1280,720);
    assert(a->w==640 && b->w==1600 && c->w==716 && orig->w==w && e->w==1280);
    auto place=viewport({5,20,1600,900},w,h,a->w,a->h);
    assert(place.x==480 && place.y==270 && place.w==640 && place.h==360);
    assert(viewport({5,20,716,403},w,h,b->w,b->h).w==716);
    assert(viewport({0,0,3840,2160},w,h,w,h).w==3840);
    D3D11_MAPPED_SUBRESOURCE m{};
    assert(q.mapOriginal(*orig,m));
    for(UINT y=0;y<h;y++)assert(!memcmp(pixels.data()+y*w,static_cast<BYTE*>(m.pData)+m.RowPitch*y,w*4));
    q.screen->Unmap(q.staging.Get(),0);
    assert(a->consumer->AcquireSync(1,500)==S_OK);
    d.Width=a->w;d.Height=a->h;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    assert(SUCCEEDED(q.dst->CreateTexture2D(&d,nullptr,&stage)));
    q.screen->CopyResource(stage.Get(),a->read.Get());
    assert(SUCCEEDED(a->consumer->ReleaseSync(0)));
    assert(SUCCEEDED(q.screen->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
    for(UINT y=0;y<a->h;y++){
        auto row=reinterpret_cast<UINT*>(static_cast<BYTE*>(m.pData)+m.RowPitch*y);
        for(UINT x=0;x<a->w;x++)assert(row[x]==0xff555555);
    }
    q.screen->Unmap(stage.Get(),0);
    puts("PASS: mixed sizes, centered old frames, full-resolution restoration, 3:1 stripe average");
}
void testOddFootprint(ID3D11Device* dev){
    // 1920 -> 716 has a non-integer footprint: the 2x2 bilinear taps must match the exact area average.
    Queue q;
    constexpr UINT w=1920,h=1080;
    std::vector<UINT> pixels(w*h);
    for(UINT y=0;y<h;y++)for(UINT x=0;x<w;x++)pixels[y*w+x]=x%3==0?0xffffffff:0xff000000;
    D3D11_TEXTURE2D_DESC d{w,h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET};
    D3D11_SUBRESOURCE_DATA data{pixels.data(),4*w,0};
    ComPtr<ID3D11Texture2D> src,stage;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,&data,&src)));
    assert(q.init(dev,w,h,{0,0,737,403}) && q.storedW==716 && q.storedH==403);
    // It is made smaller on the host's context. The host has just drawn the picture, and nothing it has set may change
    // how it is made smaller, or be lost.
    const auto dc=q.encoder.Get();
    ComPtr<ID3D11RenderTargetView> target;ComPtr<ID3D11ShaderResourceView> other;ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;ComPtr<ID3D11SamplerState> sampler;ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11BlendState> none;ComPtr<ID3D11RasterizerState> raster;
    D3D11_TEXTURE2D_DESC little{4,4,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    D3D11_SAMPLER_DESC s{D3D11_FILTER_MIN_MAG_MIP_POINT,D3D11_TEXTURE_ADDRESS_WRAP,D3D11_TEXTURE_ADDRESS_WRAP,D3D11_TEXTURE_ADDRESS_WRAP};
    s.ComparisonFunc=D3D11_COMPARISON_NEVER;
    const D3D11_BUFFER_DESC c{16,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER};
    D3D11_BLEND_DESC writesNothing{};
    writesNothing.RenderTarget[0]={FALSE,D3D11_BLEND_ONE,D3D11_BLEND_ZERO,D3D11_BLEND_OP_ADD,D3D11_BLEND_ONE,D3D11_BLEND_ZERO,D3D11_BLEND_OP_ADD,0};
    D3D11_RASTERIZER_DESC cut{D3D11_FILL_WIREFRAME,D3D11_CULL_FRONT};
    cut.ScissorEnable=TRUE;
    assert(SUCCEEDED(dev->CreateRenderTargetView(src.Get(),nullptr,&target)) && SUCCEEDED(dev->CreateTexture2D(&little,nullptr,&texture)) &&
        SUCCEEDED(dev->CreateShaderResourceView(texture.Get(),nullptr,&other)) && SUCCEEDED(dev->CreateVertexShader(quadCode,sizeof quadCode,nullptr,&vs)) &&
        SUCCEEDED(dev->CreatePixelShader(pixelCode,sizeof pixelCode,nullptr,&ps)) && SUCCEEDED(dev->CreateSamplerState(&s,&sampler)) &&
        SUCCEEDED(dev->CreateBuffer(&c,nullptr,&buffer)) && SUCCEEDED(dev->CreateBlendState(&writesNothing,&none)) && SUCCEEDED(dev->CreateRasterizerState(&cut,&raster)));
    const D3D11_VIEWPORT view{1,2,3,4,0,1};
    const D3D11_RECT tiny{0,0,1,1};
    dc->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);dc->OMSetBlendState(none.Get(),nullptr,1);
    dc->RSSetState(raster.Get());dc->RSSetViewports(1,&view);dc->RSSetScissorRects(1,&tiny);
    dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);dc->VSSetShader(vs.Get(),nullptr,0);dc->PSSetShader(ps.Get(),nullptr,0);
    dc->PSSetSamplers(0,1,sampler.GetAddressOf());dc->PSSetConstantBuffers(0,1,buffer.GetAddressOf());dc->PSSetShaderResources(0,1,other.GetAddressOf());
    int key{};
    assert(sent(q,q.claim(),&key,src.Get()));
    {
        ComPtr<ID3D11RenderTargetView> a;ComPtr<ID3D11BlendState> b;ComPtr<ID3D11RasterizerState> e;ComPtr<ID3D11VertexShader> g;ComPtr<ID3D11PixelShader> h1;
        ComPtr<ID3D11SamplerState> i;ComPtr<ID3D11Buffer> j;ComPtr<ID3D11ShaderResourceView> k;
        UINT mask,count=1;D3D11_VIEWPORT now;D3D11_PRIMITIVE_TOPOLOGY topology;
        dc->OMGetRenderTargets(1,&a,nullptr);dc->OMGetBlendState(&b,nullptr,&mask);dc->RSGetState(&e);dc->RSGetViewports(&count,&now);dc->IAGetPrimitiveTopology(&topology);
        dc->VSGetShader(&g,nullptr,nullptr);dc->PSGetShader(&h1,nullptr,nullptr);dc->PSGetSamplers(0,1,&i);dc->PSGetConstantBuffers(0,1,&j);dc->PSGetShaderResources(0,1,&k);
        assert(a==target && b==none && mask==1 && e==raster && count==1 && !memcmp(&now,&view,sizeof view) && topology==D3D11_PRIMITIVE_TOPOLOGY_LINELIST &&
            g==vs && h1==ps && i==sampler && j==buffer && k==other);
    }
    dc->ClearState();
    auto f=q.find(&key);
    assert(f && f->consumer->AcquireSync(1,500)==S_OK);
    d.Width=716;d.Height=403;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    assert(SUCCEEDED(q.dst->CreateTexture2D(&d,nullptr,&stage)));
    q.screen->CopyResource(stage.Get(),f->read.Get());
    assert(SUCCEEDED(f->consumer->ReleaseSync(0)));
    D3D11_MAPPED_SUBRESOURCE m{};
    assert(SUCCEEDED(q.screen->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
    auto row=static_cast<const BYTE*>(m.pData)+m.RowPitch*200;
    const double step=double(w)/716;
    for(UINT x=0;x<716;x++){
        double lo=x*step,hi=std::min(lo+step,double(w)),sum=0;
        for(UINT t=UINT(lo);t<hi;t++)if(t%3==0)sum+=std::min(hi,t+1.0)-std::max(lo,double(t));
        assert(std::abs(row[x*4]-sum/step*255)<=1.0);
    }
    q.screen->Unmap(stage.Get(),0);
    puts("PASS: non-integer footprint matches the exact area average, whatever the host has set, and leaves that as it was");
}
// A picture of the same size has to come through as it is, up to the width of 4K, and a much smaller one as the mean of
// its area.
void testBlit(ID3D11Device* dev){
    ComPtr<ID3D11DeviceContext> dc;
    dev->GetImmediateContext(&dc);
    Blit blit;
    assert(blit.init(dev));
    const auto draw=[&](UINT w,UINT h,const std::vector<UINT>& pixels,UINT outW,UINT outH,Rect area={}){
        ComPtr<ID3D11Texture2D> from,to,stage;
        ComPtr<ID3D11ShaderResourceView> view;
        ComPtr<ID3D11RenderTargetView> target;
        D3D11_TEXTURE2D_DESC d{w,h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
        const D3D11_SUBRESOURCE_DATA data{pixels.data(),4*w,0};
        assert(SUCCEEDED(dev->CreateTexture2D(&d,&data,&from)) && SUCCEEDED(dev->CreateShaderResourceView(from.Get(),nullptr,&view)));
        d.Width=outW;d.Height=outH;d.BindFlags=D3D11_BIND_RENDER_TARGET;
        assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&to)) && SUCCEEDED(dev->CreateRenderTargetView(to.Get(),nullptr,&target)));
        d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&stage)));
        blit.draw(dc.Get(),target.Get(),view.Get(),w,h,area.w?area:Rect{0,0,int(outW),int(outH)});
        dc->CopyResource(stage.Get(),to.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
        std::vector<UINT> out(size_t(outW)*outH);
        for(UINT y=0;y<outH;y++)memcpy(&out[size_t(y)*outW],static_cast<BYTE*>(m.pData)+size_t(y)*m.RowPitch,outW*4);
        dc->Unmap(stage.Get(),0);
        return out;
    };
    std::mt19937 random(2);
    for(UINT w:{1920u,3440u,3840u}){
        std::vector<UINT> noise(size_t(w)*256);
        for(auto& p:noise)p=random()|0xff000000;
        assert(draw(w,256,noise,w,256)==noise);
    }
    std::vector<UINT> stripes(1920*1080);
    for(size_t i=0;i<stripes.size();i++)stripes[i]=i%1920/7%2?0xffffffff:0xff000000;
    for(UINT w:{716u,119u,61u}){
        const UINT h=w*9/16;
        const auto out=draw(1920,1080,stripes,w,h);
        const double step=1920./w;
        for(UINT x=0;x<w;x++){
            double sum=0;
            for(UINT t=UINT(x*step);t<1920 && t<(x+1)*step;t++)if(t/7%2)sum+=std::min((x+1)*step,t+1.)-std::max(x*step,double(t));
            assert(std::abs(int(out[size_t(h/2)*w+x]&255)-sum/step*255)<=1.5);
        }
    }
    // Smaller by more than 32, along one axis only, larger, and in a part of the target. A slope has the value of its middle.
    std::vector<UINT> slope(1920*1080);
    for(UINT y=0;y<1080;y++)for(UINT x=0;x<1920;x++)slope[size_t(y)*1920+x]=0xff000000|(x*255+960)/1919|((y*255+540)/1079)<<8;
    const struct { UINT w,h; Rect area; } cases[]{{40,23,{}},{1920,403,{}},{700,1080,{}},{3840,2160,{}},{900,700,{31,57,800,450}},{2200,1300,{17,9,2000,1125}}};
    for(auto& c:cases){
        const auto out=draw(1920,1080,slope,c.w,c.h,c.area);
        const Rect a=c.area.w?c.area:Rect{0,0,int(c.w),int(c.h)};
        for(int y=0;y<a.h;y++)for(int x=0;x<a.w;x++){
            const UINT got=out[size_t(y+a.y)*c.w+x+a.x];
            const auto want=[](int at,int out,double in){return std::clamp((at+.5)*in/out-.5,0.,in-1)*255/(in-1);};
            assert(std::abs(int(got&255)-want(x,a.w,1920))<=1.6 && std::abs(int(got>>8&255)-want(y,a.h,1080))<=1.6);
        }
    }
    puts("PASS: pictures drawn at their own size stay as they are, and small ones hold the mean of their area");
}
void testLanding(){
    // A pinhole camera 1024 away from the plane, like the host's. A row for each output.
    std::mt19937 random(3);
    auto number=[&](float lo,float hi){return std::uniform_real_distribution<float>(lo,hi)(random);};
    int inside=0,behind=0;
    for(int i=0;i<4000;i++){
        const float a=number(0,6.3f),b=number(-1.5f,1.5f),x=number(-1500,1500),y=number(-900,900),z=number(-1200,1500),s=number(.05f,3);
        const float right[3]{std::cos(a)*std::cos(b)*s,std::sin(a)*std::cos(b)*s,std::sin(b)*s},down[3]{-std::sin(a)*s,std::cos(a)*s,0};
        float m[16]{};
        auto row=[&](int k,float dx,float dy,float dz,float d){
            m[k*4]=right[0]*dx+right[1]*dy+right[2]*dz;m[k*4+1]=down[0]*dx+down[1]*dy+down[2]*dz;m[k*4+3]=x*dx+y*dy+z*dz+d;
        };
        row(0,1.f/960,0,0,0);row(1,0,-1.f/540,0,0);row(3,0,0,1.f/1024,1);
        const UINT w=1+random()%400,h=1+random()%300;
        Area area{};
        if(!landing(m,w,h,1920,1080,area)){++behind;continue;}
        assert(area.left<=area.right && area.right<=1920 && area.top<=area.bottom && area.bottom<=1080);
        for(int v=0;v<=20;v++)for(int u=0;u<=20;u++){
            const float px=(u/20.f-.5f)*w,py=(v/20.f-.5f)*h;
            const auto out=[&](int k){return px*m[k*4]+py*m[k*4+1]+m[k*4+3];};
            const float sx=(out(0)/out(3)+1)*960,sy=(1-out(1)/out(3))*540;
            if(sx<0 || sy<0 || sx>=1920 || sy>=1080)continue;
            ++inside;
            assert(UINT(sx)>=area.left && UINT(sx)<area.right && UINT(sy)>=area.top && UINT(sy)<area.bottom);
        }
    }
    assert(inside>100000 && behind);
    puts("PASS: the copied part of the frame holds every pixel of tilted and distant pictures");
}
void testTextures(ID3D11Device* dev){
    const auto make=[&](UINT side){
        D3D11_TEXTURE2D_DESC d{side,side,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET|D3D11_BIND_UNORDERED_ACCESS};
        ComPtr<ID3D11Texture2D> t;
        assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&t)));
        return t;
    };
    const auto references=[](IUnknown* p){p->AddRef();return p->Release();};
    // The owner and two users. Only the last one to go may hand the texture on.
    Shares shared;
    auto t=make(8);
    shared.add(t.Get());shared.add(t.Get());
    assert(references(t.Get())==3 && shared.has(t.Get()));
    assert(shared.leave(t.Get()));t->Release();
    assert(shared.leave(t.Get()));t->Release();
    assert(!shared.has(t.Get()) && !shared.leave(t.Get()) && references(t.Get())==1);
    Views kept;
    int made=0;
    const auto shader=[&](ID3D11Texture2D* p){
        ComPtr<ID3D11ShaderResourceView> v;
        kept.get(p,v.GetAddressOf(),[&](auto out){++made;dev->CreateShaderResourceView(p,nullptr,out);});
        return v;
    };
    const auto target=[&](ID3D11Texture2D* p){
        ComPtr<ID3D11RenderTargetView> v;
        kept.get(p,v.GetAddressOf(),[&](auto out){++made;dev->CreateRenderTargetView(p,nullptr,out);});
        return v;
    };
    assert(shader(t.Get())!=shader(t.Get()) && made==2 && !kept.size()); // off: always new
    kept.on=true;made=0;
    const auto first=shader(t.Get());
    assert(shader(t.Get())==first && target(t.Get())==target(t.Get()) && made==2 && kept.size()==1);
    // Without the host's own reference the texture goes once enough was released, and only then.
    auto other=make(8);
    shader(other.Get());
    auto gone=other.Get();
    gone->AddRef();
    other.Reset();
    kept.released(1<<20);
    assert(kept.size()==2 && references(gone)==2);
    gone->Release();
    kept.released(64<<20);
    assert(kept.size()==1 && shader(t.Get())==first);
    ComPtr<ID3D11UnorderedAccessView> none;
    kept.get(make(8).Get(),none.GetAddressOf(),[](auto){});
    assert(!none && kept.size()==1);
    kept.clear();
    assert(!kept.size() && references(t.Get())==1);
    puts("PASS: shared pictures and kept views are let go with their texture");
}
// A frame of 10 textures of 8 MB in the host's kind of store: least recently used goes first.
void testRoom(){
    for(const bool same:{true,false}){
        Room needed;
        std::vector<D3D11_TEXTURE2D_DESC> store;
        uint64_t limit=40<<20,made=0,now=1000;
        for(UINT frame=0;frame<30;frame++,now+=33){
            made=0;
            for(UINT i=0;i<10;i++){
                const D3D11_TEXTURE2D_DESC d{1024,same?1024+i:2000+frame*10+i,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0}};
                const auto found=std::find_if(store.begin(),store.end(),[&](auto& e){return e.Height==d.Height;});
                if(found!=store.end())store.erase(found);
                else{++made;const auto more=needed.missed(d,now);assert(!more || needed.recent(now));limit+=more;} // createTexture() asks recent() first
                store.push_back(d);
                bool dropped=false;
                for(;;){
                    uint64_t used=0;
                    for(auto& e:store)used+=Room::bytes(e);
                    if(used<=limit)break;
                    store.erase(store.begin());dropped=true;
                }
                needed.released(d,dropped,now);
            }
        }
        // Sizes that come back are kept in no more room than they need. Sizes that never do get none.
        assert(same?!made && limit<=(90<<20):limit==(40<<20));
    }
    // After a heavy part the store has to hold only what comes back to it now. Sizes that take turns all count.
    Room used;
    std::array<int,30> textures{};
    const D3D11_TEXTURE2D_DESC d{1024,1024,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0}};
    uint64_t now=10000;
    std::vector<uint64_t> told;
    const auto play=[&](size_t from,size_t count,UINT frames,UINT ms=20){
        told.clear();
        for(UINT frame=0;frame<frames;frame++)
            for(size_t i=from+frame%2;i<from+count;i+=2,now+=ms*2/count)if(const auto need=used.needed(&textures[i],d,now))told.push_back(*need>>20);
    };
    play(0,20,151);
    assert(told==std::vector<uint64_t>({160,160,160}));
    play(0,10,150);
    assert(told==std::vector<uint64_t>({160,120,80}));
    now+=2000; // the store was as small as usual in between
    play(20,10,10,400);
    assert(told==std::vector<uint64_t>({80,80,80}));
    puts("PASS: the store of textures grows only by what comes back, and shrinks to what is in use");
}
// Only a shader that replaces the whole pixel may draw to a picture with unknown contents.
void testShaders(){
    const auto all=[](const char* text,const char* profile="ps_5_0"){
        ComPtr<ID3DBlob> code,errors;
        assert(SUCCEEDED(D3DCompile(text,strlen(text),nullptr,nullptr,nullptr,"m",profile,0,0,&code,&errors)));
        assert(!writesAll(code->GetBufferPointer(),40));
        return writesAll(code->GetBufferPointer(),code->GetBufferSize());
    };
    assert(all("Texture2D t;float4 m(float4 p:SV_Position):SV_Target{return t[uint2(p.xy)]*2;}"));
    assert(all("Texture2D t;float4 m(float4 p:SV_Position):SV_Target{if(p.x<9)return 0;return t[uint2(p.yx)];}","ps_4_0"));
    assert(!all("Texture2D t;float4 m(float4 p:SV_Position):SV_Target{float4 c=t[uint2(p.xy)];clip(c.a-.5);return c;}"));
    assert(!all("float4 m(float4 p:SV_Position):SV_Target{if(p.x<9)discard;return 1;}"));
    assert(!all("float3 m(float4 p:SV_Position):SV_Target{return 1;}"));
    assert(!all("struct O{float4 a:SV_Target;uint b:SV_Coverage;};O m(float4 p:SV_Position){O o;o.a=1;o.b=p.x<9;return o;}"));
    assert(!all("struct O{float4 a:SV_Target0;float4 b:SV_Target1;};O m(float4 p:SV_Position){O o;o.a=o.b=1;return o;}"));
    assert(!all("float4 m(uint i:SV_VertexID):SV_Position{return i;}","vs_5_0"));
    assert(!writesAll(nullptr,0));
    puts("PASS: shaders that leave pixels or channels alone are told apart");
}
// How much of each pixel a figure or a line along it covers, worked out in doubles from very short edges.
std::vector<double> coverage(const std::vector<Curve>& curves,double half,UINT w,UINT h){
    struct P { double x,y; };
    std::vector<P> p;
    for(auto& c:curves){
        const int n=c.isLine()?1:400;
        for(int i=0;i<n;i++){
            const double t=double(i)/n,u=1-t,k[4]{u*u*u,3*u*u*t,3*u*t*t,t*t*t};
            P q{};
            for(int j=0;j<4;j++){q.x+=k[j]*c.points[j].x;q.y+=k[j]*c.points[j].y;}
            if(p.empty() || std::hypot(q.x-p.back().x,q.y-p.back().y)>1e-9)p.push_back(q);
        }
    }
    std::vector<double> out(size_t(w)*h);
    const auto edge=[&](P a,P b){ // adds what is to the right of it
        const double way=b.y>a.y?1:-1;
        if(way<0)std::swap(a,b);
        for(int y=std::max(0,int(std::floor(a.y)));y<int(h) && y<b.y;y++){
            const double y0=std::max(a.y,double(y)),y1=std::min(b.y,y+1.);
            if(y1<=y0)continue;
            const double k=(b.x-a.x)/(b.y-a.y),x0=a.x+(y0-a.y)*k,x1=a.x+(y1-a.y)*k,l=std::min(x0,x1),r=std::max(x0,x1);
            for(int x=std::max(0,int(std::floor(l)));x<int(w);x++){
                const double lo=std::clamp(l,double(x),x+1.),hi=std::clamp(r,double(x),x+1.);
                const double c=r-l<1e-12?x+1-lo:(std::max(0.,std::min(r,double(x))-l)+(hi-lo)*(x+1-(lo+hi)/2))/(r-l);
                out[size_t(y)*w+x]+=way*(y1-y0)*c;
            }
        }
    };
    const size_t n=p.size();
    const auto ring=[&](const std::vector<P>& q){for(size_t i=0;i<n;i++)edge(q[i],q[(i+1)%n]);};
    if(half>0){
        std::vector<P> one(n),two(n);
        const auto way=[&](size_t i){const auto a=p[i%n],b=p[(i+1)%n];const double l=std::hypot(b.x-a.x,b.y-a.y);return P{(b.x-a.x)/l,(b.y-a.y)/l};};
        for(size_t i=0;i<n;i++){
            const auto a=way(i+n-1),b=way(i);
            const double k=1+a.x*b.x+a.y*b.y,x=-(a.y+b.y)*half/k,y=(a.x+b.x)*half/k;
            one[i]={p[i].x+x,p[i].y+y};two[n-1-i]={p[i].x-x,p[i].y-y};
        }
        ring(one);ring(two);
    }
    else ring(p);
    for(auto& v:out)v=std::min(std::abs(v),1.);
    return out;
}
void testFigures(ID3D11Device* dev){
    FigurePainter painter;
    ComPtr<ID3D11DeviceContext> dc;
    dev->GetImmediateContext(&dc);
    D3D11_TEXTURE2D_DESC d{2600,2600,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ};
    ComPtr<ID3D11Texture2D> stage;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&stage)));
    d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;d.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    // What a texture still holds that was used before. Blending keeps what is not a number, even times 0.
    const float color[4]{.25f,1,.5f,.5f},dirt[2][4]{{.7f,.1f,.2f,.9f},{NAN,INFINITY,-INFINITY,NAN}};
    int turn=0;
    int allocated=0;
    // The largest difference to the exact coverage, or -1 if the figure is left to the host.
    const auto off=[&](const std::vector<Curve>& curves,float half,UINT w,UINT h){
        ComPtr<ID3D11Texture2D> image;
        allocated=0;
        const bool taken=painter.paint(dc.Get(),curves.data(),curves.size(),half,w,h,color,[&]{
            auto size=d;
            size.Width=w;size.Height=h;
            ComPtr<ID3D11RenderTargetView> view;
            assert(!allocated++ && SUCCEEDED(dev->CreateTexture2D(&size,nullptr,&image)) && SUCCEEDED(dev->CreateRenderTargetView(image.Get(),nullptr,&view)));
            dc->ClearRenderTargetView(view.Get(),dirt[turn++&1]);
            return image.Get();
        });
        assert(taken==(allocated==1));
        if(!taken)return -1.;
        const auto want=coverage(curves,half,w,h);
        const D3D11_BOX box{0,0,0,w,h,1};
        dc->CopySubresourceRegion(stage.Get(),0,0,0,0,image.Get(),0,&box);
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
        double most=0;
        const auto empty=[&](int x,int y){return want[size_t(std::clamp(y,0,int(h)-1))*w+std::clamp(x,0,int(w)-1)]<1e-9;};
        for(UINT y=0;y<h;y++)for(UINT x=0;x<w;x++){
            DirectX::PackedVector::XMHALF4 pixel;
            memcpy(&pixel,static_cast<BYTE*>(m.pData)+y*m.RowPitch+x*8,8);
            DirectX::XMFLOAT4A got;
            DirectX::XMStoreFloat4A(&got,DirectX::PackedVector::XMLoadHalf4(&pixel));
            const double c=want[size_t(y)*w+x];
            const double apart=std::max({std::abs(got.x-c*.125)*8,std::abs(got.y-c*.5)*2,std::abs(got.z-c*.25)*4,std::abs(got.w-c*.5)*2});
            most=std::isfinite(got.x+got.y+got.z+got.w)?std::max(most,apart):INFINITY;
            // Away from the outline nothing may be left: the host's outline effect adds it up over thousands of pixels.
            if(!half && empty(x,y) && empty(x-2,y) && empty(x+2,y) && empty(x,y-2) && empty(x,y+2))assert(got.w==0);
        }
        dc->Unmap(stage.Get(),0);
        return most;
    };
    const auto polygon=[](const std::vector<D2D1_POINT_2F>& p){
        GlyphOutline o;
        o.polygon(p.data(),UINT(p.size()));
        return std::vector<Curve>(o.sink.curves.data(),o.sink.curves.data()+o.sink.curves.size());
    };
    const auto oval=[](float x,float y,float rx,float ry,bool clockwise=true){
        GlyphOutline o;
        o.sink.BeginFigure({x+rx,y},D2D1_FIGURE_BEGIN_FILLED);
        for(const float to:{x-rx,x+rx}){
            const D2D1_ARC_SEGMENT arc{{to,y},{rx,ry},0,D2D1_SWEEP_DIRECTION(clockwise),D2D1_ARC_SIZE_LARGE};
            o.sink.AddArc(&arc);
        }
        o.sink.EndFigure(D2D1_FIGURE_END_CLOSED);
        return std::vector<Curve>(o.sink.curves.data(),o.sink.curves.data()+o.sink.curves.size());
    };
    double most=0;
    for(const UINT size:{16u,40u,80u,200u,480u,1024u})for(const float line:{0.f,1.f,10.f,size/2.f-1})for(const bool clockwise:{true,false}){
        if(line==10 && size<40)continue;
        const float r=(size-line)/2,c=size/2.f;
        const double got=off(oval(c,c,r,r,clockwise),line/2,size,size);
        if(got<0 || got>=.08)printf("  circle of %u with a line of %.0f, clockwise %d: off by %.3f\n",size,line,clockwise,got);
        assert(got>=0);
        most=std::max(most,got);
    }
    assert(most<.08);
    assert(off(oval(100,60,97,55),4,200,120)<.08 && off(oval(60,60,90,20),0,120,120)<.08);
    for(const float line:{0.f,30.f}){ // more than the host's largest preview
        const double got=off(oval(1300,1300,1300-line/2,1300-line/2),line/2,2600,2600);
        if(!(got>=0 && got<.08))printf("  circle of 2600 with a line of %.0f: off by %.3f\n",line,got);
        assert(got>=0 && got<.08);
    }
    // Where a line is wider than the bend at the tip of an oval its inner side goes back. That is for the host.
    std::mt19937 any(11);
    int painted=0,left=0;
    double worst=0;
    for(int i=0;i<600;i++){
        const auto pick=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(any);};
        const D2D1_SIZE_U given[]{{100,200},{197,330},{237,183},{79,55},{200,100}};
        const float wide[]{40,76.15f,78,23,40};
        const UINT w=i<5?given[i].width:UINT(pick(10,300)),h=i<5?given[i].height:UINT(pick(10,300));
        const float line=i<5?wide[i]:pick(.5f,std::min(w,h)*.48f);
        const double got=off(oval(w/2.f,h/2.f,(w-line)/2,(h-line)/2),line/2,w,h);
        if(got>=.12)printf("  oval of %ux%u with a line of %.2f: off by %.3f\n",w,h,line,got);
        got<0?left++:painted++;
        worst=std::max(worst,got);
    }
    printf("  %d ovals with lines, off by %.3f at most, %d left to the host\n",painted,worst,left);
    assert(worst<.12 && painted>200);
    printf("PASS: circles are painted, whole and as a line, off by %.3f at most\n",most);
    // A square that fills the texture and one between the pixels, frames, corners in every direction, and holes in the line.
    const D2D1_POINT_2F all[]{{0,0},{300,0},{300,200},{0,200}};
    assert(off(polygon({all,all+4}),0,300,200)==0 && FigurePainter::smooth(oval(9,9,5,5).data(),6,4.98f) && !FigurePainter::smooth(oval(9,9,5,5).data(),6,5.1f));
    // The arcs of a circle bend a little more than it does. A line that all but closes it would lie on itself there.
    assert(FigurePainter::smooth(oval(512,512,256.5f,256.5f).data(),6,255.5f) && !FigurePainter::smooth(oval(2001,2001,1000.5f,1000.5f).data(),6,1000));
    assert(off(polygon({{3.25f,4.5f},{96.75f,4.5f},{96.75f,60.125f},{3.25f,60.125f}}),0,100,64)<.002);
    assert(off(polygon({{5,5},{95,5},{95,59},{5,59}}),4,100,64)<.002);
    assert(off(polygon({{5,5},{5,59},{95,59},{95,5}}),4,100,64)<.002);
    assert(off(polygon({{2.3f,0},{2.3000026f,90},{90,90},{90,0}}),0,100,90)<.002); // almost upright
    // Too sharp, wider than the figure, and nothing at all are left to the host before anything is allocated.
    assert(off(polygon({{0,0},{80,0},{40,2}}),1,90,20)==-1 && off(polygon({{2,2},{3,2},{3,7},{2,7}}),2,20,20)==-1 && off({},0,9,9)==-1);
    // Figures around a middle with corners, inlets and curves, some partly outside of the texture.
    std::mt19937 random(7);
    const auto pick=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(random);};
    int filled=0,lines=0,refused=0;
    most=0;
    for(int i=0;i<400;i++){
        const UINT w=UINT(pick(8,i%10?200.f:1024.f)),h=UINT(pick(8,i%10?200.f:1024.f)),n=UINT(pick(3,i%3?9.f:40.f));
        const float x=w*pick(.3f,.7f),y=h*pick(.3f,.7f),reach=float(std::min(w,h))*pick(.2f,.8f),dent=i%4?pick(.3f,1):1;
        std::vector<D2D1_POINT_2F> p;
        const float begin=pick(0,6.28f);
        for(UINT k=0;k<n;k++){
            const float a=begin+(i&1?1:-1)*6.2831853f*(k+pick(0,.5f))/n,l=reach*(k&1?dent:1);
            p.push_back({x+l*std::cos(a),y+l*std::sin(a)});
        }
        auto curves=polygon(p);
        if(i%5==0)for(auto& c:curves){ // round sides
            const float dx=(c.points[3].x-c.points[0].x)*.1f,dy=(c.points[3].y-c.points[0].y)*.1f;
            for(int k:{1,2}){c.points[k].x+=dy;c.points[k].y-=dx;}
        }
        const float half=i%2?0:pick(.3f,4);
        const double got=off(curves,half,w,h);
        if(got<0){assert(half>0);refused++;continue;}
        if(got>=.12)printf("  %d: %ux%u, %u corners, line %.2f: off by %.3f\n",i,w,h,n,half*2,got);
        most=std::max(most,got);
        (half>0?lines:filled)++;
    }
    printf("  %d figures and %d lines, off by %.3f at most, %d lines left to the host\n",filled,lines,most,refused);
    assert(most<.125 && filled==200 && lines>100); // two edges in a pixel can each be off by a 16th
    // The left curve goes up again in its lower half, so that there are four sides. Cut in two each half needs fewer edges.
    std::vector<Curve> inlet{{{{10,100},{40,-20},{160,-20},{190,100}}},Curve::line({190,100},{160,180}),Curve::line({160,180},{100,120}),Curve::line({100,120},{40,180}),Curve::line({40,180},{10,100})};
    assert(off(inlet,0,200,200)<.12);
    // Edges that are nearly level, across the rows and from side to side.
    for(int i=0;i<200;i++){
        const auto from=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(any);};
        const UINT w=i%2?1024:2600,h=32;
        const float x0=from(1,w*.2f),x1=from(w*.8f,w-1.f),y=from(4,12),z=from(18,28);
        const double got=off(polygon({{x0,y+from(-3,3)},{x1,y},{x1-2,z},{x0+3,z+from(-3,3)}}),0,w,h);
        if(!(got>=0 && got<.0015))printf("  %d: a flat figure is off by %.5f\n",i,got);
        assert(got>=0 && got<.0015);
    }
    // Without a texture, or with one that cannot be drawn to, the host has to do it.
    assert(!painter.paint(dc.Get(),oval(20,20,19,19).data(),6,0,40,40,color,[&]{return static_cast<ID3D11Texture2D*>(nullptr);}));
    {
        ComPtr<ID3D11Texture2D> other;
        auto size=d;
        size.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        assert(SUCCEEDED(dev->CreateTexture2D(&size,nullptr,&other)));
        assert(!painter.paint(dc.Get(),oval(20,20,19,19).data(),6,0,40,40,color,[&]{return other.Get();}));
    }
    // More than the ring buffer holds.
    const auto many=oval(20,20,19,19);
    for(int i=0;i<2500;i++){
        static ComPtr<ID3D11Texture2D> image;
        auto size=d;
        size.Width=size.Height=40;
        if(!image)assert(SUCCEEDED(dev->CreateTexture2D(&size,nullptr,&image)));
        assert(painter.paint(dc.Get(),many.data(),many.size(),0,40,40,color,[&]{return image.Get();}));
    }
    assert(off(many,2,40,40)<.08);
    // The host's state survives.
    dc->ClearState();
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11RenderTargetView> view,bound;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&image)) && SUCCEEDED(dev->CreateRenderTargetView(image.Get(),nullptr,&view)));
    const D3D11_VIEWPORT area{1,2,30,40,0,1};
    const UINT stride=20,offset=4;
    const D3D11_BUFFER_DESC vertices{64,D3D11_USAGE_DEFAULT,D3D11_BIND_VERTEX_BUFFER};
    ComPtr<ID3D11Buffer> hostBuffer;
    assert(SUCCEEDED(dev->CreateBuffer(&vertices,nullptr,&hostBuffer)));
    dc->OMSetRenderTargets(1,view.GetAddressOf(),nullptr);
    dc->RSSetViewports(1,&area);
    dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    dc->IASetVertexBuffers(0,1,hostBuffer.GetAddressOf(),&stride,&offset);
    dc->VSSetShader(painter.vs[painter.curved].Get(),nullptr,0);
    assert(off(many,0,40,40)<.08);
    ComPtr<ID3D11VertexShader> shader;ComPtr<ID3D11PixelShader> pixel;ComPtr<ID3D11BlendState> blend;ComPtr<ID3D11Buffer> buffer;ComPtr<ID3D11InputLayout> layout;
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    D3D11_VIEWPORT gotArea{};
    UINT gotStride{},gotOffset{},one=1;
    dc->OMGetRenderTargets(1,&bound,nullptr);dc->OMGetBlendState(&blend,nullptr,nullptr);
    dc->VSGetShader(&shader,nullptr,nullptr);dc->PSGetShader(&pixel,nullptr,nullptr);
    dc->IAGetPrimitiveTopology(&topology);dc->IAGetInputLayout(&layout);dc->IAGetVertexBuffers(0,1,&buffer,&gotStride,&gotOffset);
    dc->RSGetViewports(&one,&gotArea);
    assert(bound==view && !blend && shader==painter.vs[painter.curved] && !pixel && !layout && topology==D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    assert(buffer==hostBuffer && gotStride==stride && gotOffset==offset && one==1 && !memcmp(&area,&gotArea,sizeof area));
    dc->ClearState();
    // The slots that our shaders use may be somebody else's.
    ComPtr<ID3D11Buffer> theirs,ours,gotCorners,gotPixels;
    ComPtr<ID3D11SamplerState> theirSampler,ourSampler,gotSampler;
    const D3D11_BUFFER_DESC small_{64,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER};
    D3D11_SAMPLER_DESC how{D3D11_FILTER_MIN_MAG_MIP_POINT,D3D11_TEXTURE_ADDRESS_WRAP,D3D11_TEXTURE_ADDRESS_WRAP,D3D11_TEXTURE_ADDRESS_WRAP};
    how.ComparisonFunc=D3D11_COMPARISON_NEVER;
    assert(SUCCEEDED(dev->CreateBuffer(&small_,nullptr,&theirs)) && SUCCEEDED(dev->CreateBuffer(&small_,nullptr,&ours)) && SUCCEEDED(dev->CreateSamplerState(&how,&theirSampler)));
    how.AddressU=D3D11_TEXTURE_ADDRESS_CLAMP;
    assert(SUCCEEDED(dev->CreateSamplerState(&how,&ourSampler)));
    dc->VSSetConstantBuffers(13,1,theirs.GetAddressOf());dc->PSSetConstantBuffers(13,1,theirs.GetAddressOf());dc->PSSetSamplers(15,1,theirSampler.GetAddressOf());
    {const HostState corners(dc.Get(),false);dc->VSSetConstantBuffers(13,1,ours.GetAddressOf());}
    {const HostState pixels(dc.Get(),true);dc->PSSetConstantBuffers(13,1,ours.GetAddressOf());dc->PSSetSamplers(15,1,ourSampler.GetAddressOf());}
    dc->VSGetConstantBuffers(13,1,&gotCorners);dc->PSGetConstantBuffers(13,1,&gotPixels);dc->PSGetSamplers(15,1,&gotSampler);
    assert(gotCorners==theirs && gotPixels==theirs && gotSampler==theirSampler);
    dc->ClearState();
    puts("PASS: figures with corners, inlets and curves cover what they should, and the host's state survives");
}
void testTexts(ID3D11Device* dev){
    constexpr UINT size=64;
    ComPtr<ID3D11DeviceContext> dc;
    dev->GetImmediateContext(&dc);
    ComPtr<ID2D1Factory> factory;
    assert(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,factory.GetAddressOf())));
    D3D11_TEXTURE2D_DESC d{size,size,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture2D> image,stage;
    ComPtr<ID3D11RenderTargetView> view;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&image)) && SUCCEEDED(dev->CreateRenderTargetView(image.Get(),nullptr,&view)));
    d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&stage)));
    TextPainter painter;
    std::vector<float> px(size*size*4);
    auto begin=[&]{const float zero[4]{};dc->ClearRenderTargetView(view.Get(),zero);assert(painter.begin(image.Get()));};
    auto read=[&]{
        painter.flush();
        dc->CopyResource(stage.Get(),image.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
        for(UINT y=0;y<size;y++)DirectX::PackedVector::XMConvertHalfToFloatStream(&px[y*size*4],4,
            reinterpret_cast<const WORD*>(static_cast<BYTE*>(m.pData)+y*m.RowPitch),2,size*4);
        dc->Unmap(stage.Get(),0);
    };
    auto near_=[&](UINT x,UINT y,UINT channel,float want,float off=.004f){
        const float got=px[(y*size+x)*4+channel];
        if(std::abs(got-want)>off)printf("(%u,%u)[%u] %f, expected %f\n",x,y,channel,got,want);
        return std::abs(got-want)<=off;
    };
    using Points=std::vector<D2D1_POINT_2F>;
    auto polygon=[&](std::initializer_list<Points> figures){
        ComPtr<ID2D1PathGeometry> path;ComPtr<ID2D1GeometrySink> sink;
        assert(SUCCEEDED(factory->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink)));
        for(auto& f:figures){
            sink->BeginFigure(f[0],D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLines(f.data()+1,UINT32(f.size()-1));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        }
        assert(SUCCEEDED(sink->Close()));
        return path;
    };
    auto box=[](float a,float b,float c,float e){return Points{{a,b},{c,b},{c,e},{a,e}};};
    const D2D1_MATRIX_3X2_F still{1,0,0,1,0,0};
    const D2D1_COLOR_F red{1,0,0,1},blue{0,0,1,1},half{1,1,1,.5f};
    // Fractional edges, a hole, a transform and an opacity.
    begin();
    auto ring=polygon({box(4.25f,4,20,20.5f),{{8,8},{8,16},{16,16},{16,8}}});
    assert(painter.draw(ring.Get(),still,red,{},0) && painter.parts.size()==8);
    assert(painter.draw(polygon({box(0,0,4,2)}).Get(),{0,2,-2,0,40,10},half,{},0));
    read();
    assert(near_(4,10,0,.75f) && near_(4,10,3,.75f) && near_(6,6,0,1) && near_(10,20,3,.5f) && near_(12,12,3,0) && near_(3,10,3,0) && near_(20,10,3,0));
    assert(near_(36,10,3,.5f) && near_(39,17,0,.5f) && near_(39,18,3,0) && near_(35,12,3,0));
    // The outline is centered on the edge, round at corners, under its own fill and over earlier glyphs.
    begin();
    assert(painter.draw(polygon({box(4,4,30,30)}).Get(),still,red,{},0));
    assert(painter.draw(polygon({box(20,20,40,40)}).Get(),still,red,blue,8));
    read();
    assert(near_(10,10,0,1) && near_(17,25,2,1) && near_(17,25,0,0) && near_(25,25,0,1) && near_(25,25,2,0) && near_(15,25,2,0));
    assert(near_(42,30,2,1) && near_(44,30,3,0) && near_(43,43,3,0,.05f) && near_(42,42,3,1,.05f));
    // Curves keep their area.
    begin();
    ComPtr<ID2D1EllipseGeometry> circle;
    ComPtr<ID2D1PathGeometry> round;ComPtr<ID2D1GeometrySink> sink;
    assert(SUCCEEDED(factory->CreateEllipseGeometry(D2D1_ELLIPSE{{32,32},20.3f,20.3f},&circle)) &&
           SUCCEEDED(factory->CreatePathGeometry(&round)) && SUCCEEDED(round->Open(&sink)) &&
           SUCCEEDED(circle->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_CUBICS_AND_LINES,nullptr,.01f,sink.Get())) && SUCCEEDED(sink->Close()));
    assert(painter.draw(round.Get(),still,half,{},0));
    read();
    double area=0;
    for(size_t i=3;i<px.size();i+=4)area+=px[i]*2;
    assert(std::abs(area-3.14159265*20.3*20.3)<4);
    for(UINT y=0;y<size;y++)for(UINT x=0;x<size;x++)if(std::hypot(x+.5-32,y+.5-32)>22.3)assert(px[(y*size+x)*4+3]==0); // as in testFigures()
    // Curves as large as the mask have all of their edges: a window of 64 pixels in eight places of a circle.
    GlyphOutline large;
    large.sink.BeginFigure({900,0},D2D1_FIGURE_BEGIN_FILLED);
    for(const float to:{-900.f,900.f}){
        const D2D1_ARC_SEGMENT arc{{to,0},{900,900},0,D2D1_SWEEP_DIRECTION_CLOCKWISE,D2D1_ARC_SIZE_LARGE};
        large.sink.AddArc(&arc);
    }
    large.sink.EndFigure(D2D1_FIGURE_END_CLOSED);
    for(int i=0;i<8;i++){
        const float x=32-900*std::cos(i*.7853982f+.1f),y=32-900*std::sin(i*.7853982f+.1f);
        begin();
        assert(painter.draw(large,{1,0,0,1,x,y},half,{},0));
        read();
        double got=0,want=0;
        for(size_t k=3;k<px.size();k+=4)got+=px[k]*2;
        for(UINT v=0;v<size*8;v++)for(UINT u=0;u<size*8;u++)want+=std::hypot((u+.5)/8-x,(v+.5)/8-y)<900?1/64.:0;
        if(std::abs(got-want)>=6)printf("  a window at %d: %.1f, expected %.1f\n",i,got,want);
        assert(std::abs(got-want)<6);
    }
    // More glyphs than the mask holds, in several flushes and ring buffer turns.
    for(int pass=0;pass<40;pass++){
        begin();
        for(int i=0;i<900;i++){
            const float x=float(i%60),y=float(i/60);
            assert(painter.draw(polygon({box(x,y,x+1,y+1),box(x,y,x+1,y+1)}).Get(),still,i%2?red:blue,{},0));
            // Big ones to fill the mask, hidden by the later small ones.
            if(i%100==0)assert(painter.draw(polygon({box(-600,-600,0,0)}).Get(),still,red,{},0));
        }
        read();
        for(UINT i=0;i<900;i++)assert(near_(i%60,i/60,i%2?0:2,1) && near_(i%60,i/60,i%2?2:0,0));
        assert(near_(61,3,3,0));
    }
    // Too large for the mask: refused without a trace.
    begin();
    assert(!painter.draw(polygon({box(0,0,3000,10)}).Get(),still,red,{},0) && painter.glyphs.empty() && painter.parts.empty());
    // The host's state survives.
    dc->OMSetRenderTargets(1,view.GetAddressOf(),nullptr);
    dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    dc->VSSetShader(painter.glyphVs.Get(),nullptr,0);
    ComPtr<ID3D11RasterizerState> cut,raster;ComPtr<ID3D11ShaderResourceView> read_;
    D3D11_RASTERIZER_DESC lines{D3D11_FILL_WIREFRAME,D3D11_CULL_FRONT};
    assert(SUCCEEDED(dev->CreateRasterizerState(&lines,&cut)));
    dc->RSSetState(cut.Get());
    ComPtr<ID3D11Texture2D> picture;ComPtr<ID3D11ShaderResourceView> hostPicture;
    const D3D11_TEXTURE2D_DESC little{4,4,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    assert(SUCCEEDED(dev->CreateTexture2D(&little,nullptr,&picture)) && SUCCEEDED(dev->CreateShaderResourceView(picture.Get(),nullptr,&hostPicture)));
    dc->PSSetShaderResources(0,1,hostPicture.GetAddressOf());
    ComPtr<ID3D11Buffer> order,gotOrder;
    const D3D11_BUFFER_DESC orderSize{64,D3D11_USAGE_DEFAULT,D3D11_BIND_INDEX_BUFFER};
    DXGI_FORMAT orderFormat{};
    UINT orderStart{};
    assert(SUCCEEDED(dev->CreateBuffer(&orderSize,nullptr,&order)));
    dc->IASetIndexBuffer(order.Get(),DXGI_FORMAT_R32_UINT,8);
    assert(painter.draw(ring.Get(),still,red,{},0));
    painter.flush();
    ComPtr<ID3D11RenderTargetView> bound;ComPtr<ID3D11VertexShader> shader;ComPtr<ID3D11BlendState> blend;
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    dc->OMGetRenderTargets(1,&bound,nullptr);
    dc->OMGetBlendState(&blend,nullptr,nullptr);
    dc->VSGetShader(&shader,nullptr,nullptr);
    dc->IAGetPrimitiveTopology(&topology);
    dc->RSGetState(&raster);
    dc->PSGetShaderResources(0,1,&read_);
    dc->IAGetIndexBuffer(&gotOrder,&orderFormat,&orderStart);
    assert(gotOrder==order && orderFormat==DXGI_FORMAT_R32_UINT && orderStart==8);
    assert(bound==view && shader==painter.glyphVs && !blend && topology==D3D11_PRIMITIVE_TOPOLOGY_LINELIST && raster==cut && read_==hostPicture);
    dc->PSSetShaderResources(0,1,std::array<ID3D11ShaderResourceView*,1>{}.data());
    assert(painter.draw(ring.Get(),still,red,{},0));
    painter.flush();
    read_.Reset();
    dc->PSGetShaderResources(0,1,&read_);
    assert(!read_ && painter.end());
    // The GPU does not take the second half. Then nothing may be left of the first, for the host to draw all of it.
    begin();
    assert(painter.draw(ring.Get(),still,red,{},0));
    painter.flush();
    const auto good=painter.ring;
    const D3D11_BUFFER_DESC closed{64,D3D11_USAGE_DEFAULT,D3D11_BIND_VERTEX_BUFFER};
    assert(SUCCEEDED(dev->CreateBuffer(&closed,nullptr,painter.ring.ReleaseAndGetAddressOf())));
    assert(painter.draw(ring.Get(),still,red,{},0));
    painter.flush();
    assert(!painter.end());
    painter.ring=good;
    read();
    assert(std::all_of(px.begin(),px.end(),[](float v){return v==0;}));
    begin();
    assert(painter.draw(ring.Get(),still,red,{},0));
    read();
    assert(painter.end() && std::any_of(px.begin(),px.end(),[](float v){return v>0;}));
    dc->ClearState();
    puts("PASS: text coverage, holes, round outlines, order, curves, mask turnover and host state");
}
// The outline taken straight from DirectWrite has to give the segments it gives through Direct2D.
void testOutlines(){
    ComPtr<ID2D1Factory> factory;ComPtr<IDWriteFactory> write;ComPtr<IDWriteFontCollection> fonts;
    assert(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,factory.GetAddressOf())) &&
           SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(write.GetAddressOf()))) &&
           SUCCEEDED(write->GetSystemFontCollection(&fonts)));
    const D2D1_MATRIX_3X2_F turned{.8f,.6f,-.6f,.8f,531.7f,487.6f};
    size_t glyphs=0,segments=0;
    TextPainter painter;
    painter.width=painter.height=1000;
    for(auto name:{L"Yu Gothic UI",L"Segoe UI",L"MS Gothic"}){
        UINT32 index{};BOOL there{};
        assert(SUCCEEDED(fonts->FindFamilyName(name,&index,&there)));
        if(!there)continue;
        ComPtr<IDWriteFontFamily> family;ComPtr<IDWriteFont> font;ComPtr<IDWriteFontFace> face;
        assert(SUCCEEDED(fonts->GetFontFamily(index,&family)) &&
               SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL,DWRITE_FONT_STRETCH_NORMAL,DWRITE_FONT_STYLE_NORMAL,&font)) &&
               SUCCEEDED(font->CreateFontFace(&face)));
        for(UINT16 g=0;g<std::min<UINT16>(face->GetGlyphCount(),3000);g++){
            auto fill=[&](ID2D1PathGeometry* path){
                ComPtr<ID2D1GeometrySink> sink;
                assert(SUCCEEDED(path->Open(&sink)) && SUCCEEDED(face->GetGlyphRunOutline(44,&g,nullptr,nullptr,1,FALSE,FALSE,sink.Get())) && SUCCEEDED(sink->Close()));
            };
            ComPtr<ID2D1PathGeometry> stored,copy;
            GlyphOutline direct;
            assert(SUCCEEDED(factory->CreatePathGeometry(&stored)) && SUCCEEDED(factory->CreatePathGeometry(&copy)));
            fill(stored.Get());fill(&direct);
            assert(direct.copyTo(copy.Get()));
            std::vector<TextPainter::Part> got[3];
            for(int i=0;i<3;i++){
                painter.x=painter.y=painter.row=0;
                assert(i==1?painter.draw(direct,turned,{},{},2):painter.draw(i?copy.Get():stored.Get(),turned,{},{},2));
                got[i].assign(painter.parts.data(),painter.parts.data()+painter.parts.size());
                if(i==1 && !got[1].empty()){ // the box, one point at a time
                    float x0=1e9f,y0=1e9f,x1=-1e9f,y1=-1e9f;
                    for(size_t c=0;c<direct.sink.curves.size();c++)for(auto p:direct.sink.curves[c].points){x0=std::min(x0,p.x);x1=std::max(x1,p.x);y0=std::min(y0,p.y);y1=std::max(y1,p.y);}
                    const float mx=(x0+x1)/2*.8f-(y0+y1)/2*.6f+531.7f,my=(x0+x1)/2*.6f+(y0+y1)/2*.8f+487.6f,rx=(x1-x0)/2*.8f+(y1-y0)/2*.6f,ry=(x1-x0)/2*.6f+(y1-y0)/2*.8f;
                    const auto& box=painter.glyphs.back();
                    const auto around=[](float at,float want){return at<=want-1 && at>want-4;}; // half the line, and whole pixels
                    assert(around(box.x0,mx-rx) && around(box.y0,my-ry) && around(-box.x1,-mx-rx) && around(-box.y1,-my-ry));
                }
                painter.parts.clear();painter.glyphs.clear();
            }
            const auto& a=got[0];
            assert(a.size()==got[1].size() && a.size()==got[2].size() &&
                   (a.empty() || (!memcmp(a.data(),got[1].data(),a.size()*sizeof a[0]) && !memcmp(a.data(),got[2].data(),a.size()*sizeof a[0]))));
            ++glyphs;segments+=a.size();
        }
    }
    assert(segments);
    // Arcs and quadratic curves, which only figures have, enclose what they enclose in Direct2D.
    std::mt19937 random(5);
    const auto pick=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(random);};
    for(int i=0;i<4000;i++){
        const D2D1_POINT_2F a{pick(0,300),pick(0,300)},b{pick(0,300),pick(0,300)},c{pick(0,300),pick(0,300)};
        const float reach=std::hypot(b.x-a.x,b.y-a.y)/2,rx=i%4?pick(1,300):reach,ry=i%3 && i%4?pick(1,300):rx;
        const D2D1_ARC_SEGMENT arc{b,{rx,ry},i%5?0:pick(-180,180),D2D1_SWEEP_DIRECTION(i&1),D2D1_ARC_SIZE(i>>1&1)};
        const D2D1_QUADRATIC_BEZIER_SEGMENT curve{c,a};
        GlyphOutline ours;
        ComPtr<ID2D1PathGeometry> theirs,copy;
        assert(SUCCEEDED(factory->CreatePathGeometry(&theirs)) && SUCCEEDED(factory->CreatePathGeometry(&copy)));
        for(ID2D1PathGeometry* path:{static_cast<ID2D1PathGeometry*>(&ours),theirs.Get()}){
            ComPtr<ID2D1GeometrySink> sink;
            assert(SUCCEEDED(path->Open(&sink)));
            sink->BeginFigure(a,D2D1_FIGURE_BEGIN_FILLED);
            sink->AddArc(arc);
            sink->AddQuadraticBezier(curve);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            assert(SUCCEEDED(sink->Close()));
        }
        assert(ours.sink.valid && ours.copyTo(copy.Get()));
        float area[2]{},more=0;
        D2D1_RECT_F box[2]{};
        assert(SUCCEEDED(theirs->ComputeArea(nullptr,.01f,&area[0])) && SUCCEEDED(copy->ComputeArea(nullptr,.01f,&area[1])));
        assert(SUCCEEDED(theirs->GetBounds(nullptr,&box[0])) && SUCCEEDED(copy->GetBounds(nullptr,&box[1])));
        for(auto side:{&D2D1_RECT_F::left,&D2D1_RECT_F::top,&D2D1_RECT_F::right,&D2D1_RECT_F::bottom})more=std::max(more,std::abs(box[0].*side-box[1].*side));
        // Direct2D takes 90 degrees at once, which is off by .03% of the radius.
        const float wide=box[0].right-box[0].left,high=box[0].bottom-box[0].top;
        assert(more<.05f+.0006f*std::max(wide,high) && std::abs(area[0]-area[1])<1+wide*high*.001f);
    }
    printf("PASS: %zu glyph outlines, %zu curves identical with and without Direct2D\n",glyphs,segments);
}
void testTags(){
    TagPattern tag;
    for(auto p:{L"^<\\?[^<>]*\\?>$",L"^[BIS]+?B>"})assert(!tag.load(p) || !tag.simple);
    for(auto p:{L"a",L"^(ab)*>",L"^\\\\.",L"^a|b(.)",L"^a*?."})assert(!tag.load(p));
    std::mt19937 random(1);
    const std::wstring body=L"0123.,,,>>>+-*BISfFgwh#ab\n<\x5b57\x3042 \r\x2028";
    size_t matched=0,never=0;
    for(auto p:{L"^\\$([^,>]*)?>",L"^s([*+-]?[0-9.]+)?(?:,([^,>]*))?(?:,([BIS]*))?(?:,([0-9.]+))?>",L"^@([^,>]*)?(?:,([0-9]*)([BIS]*))?>",
                L"^g(w|h)([+-]?[0-9.]+)?>",L"^r([0-9.]+)?>",L"^p([+-]?[0-9.]+)?(?:,([+-]?[0-9.]+))?(?:,([+-]?[0-9.]+))?>",L"^t(w|h|r)([+-]?[0-9.]+)?>",
                L"^@[+-][BIS]+?>",L"^//(?:(?!<//)(.|\n))*?//>",L"^!([0-9.]+)?([+])?>",L"^w([*]?[0-9.]+)>",L"^c([*]?[0-9.]+)?>",L"^&([^,>]+)(?:,([0-9.]+))?>",L"^#([^,>]*)?(?:,([^,>]*))?>",L"^[0-9a-fA-F]{6}$"}){
        assert(tag.load(p));
        const std::wregex expected(p);
        const wchar_t head=p[1]==L'\\'?p[2]:p[1];
        for(int i=0;i<40000;i++){
            std::wstring s;
            if(head!=L'[' && random()%8)s+=head;
            for(auto n=random()%64?random()%14:300;n--;)s+=body[random()%body.size()];
            if(random()%2)s+=L'>';
            if(head==L'[' && random()%2){s.clear();for(int n=6;n--;)s+=L"0123456789abcdefABCDEFg"[random()%23];}
            const auto first=s.c_str(),last=first+s.size();
            TagPattern::Range m[TagPattern::groupLimit];
            std::wcmatch e;
            const bool any=std::regex_search(first,last,e,expected),found=any && e[0].first==first;
            assert(tag.match(first,last,m)==(found && tag.simple));
            if(!found && tag.never(first,last)){
                assert(!any && s.find_first_of(L"\n\r\x2028\x2029")==s.npos); // the host's library lets ^ and $ match there
                ++never;
            }
            if(!found || !tag.simple)continue;
            ++matched;
            assert(int(e.size())==tag.groups);
            for(int g=0;g<tag.groups;g++)
                assert(e[g].matched==(m[g].first!=nullptr) && (!e[g].matched || (e[g].first==m[g].first && e[g].second==m[g].last)));
        }
    }
    // Patterns that the host does not have, but could: a match that may end anywhere, and as early as it can.
    for(auto p:{L"^c(a{2})?",L"^a+?",L"^[^c]+?$",L"^a*",L"^(ab|c)?",L"^a?b?",L"^[ab]+?c",L"^x[ab]*?>$"}){
        if(!tag.load(p) || !tag.simple)continue;
        const std::wregex expected(p);
        for(int i=0;i<20000;i++){
            std::wstring s;
            for(auto n=random()%8;n--;)s+=L"aabbccx>"[random()%8];
            const auto first=s.c_str(),last=first+s.size();
            TagPattern::Range m[TagPattern::groupLimit];
            std::wcmatch e;
            const bool any=std::regex_search(first,last,e,expected),found=any && e[0].first==first;
            assert(tag.match(first,last,m)==found && (!found || (m[0].last==e[0].second)) && (found || !any || !tag.never(first,last)));
        }
    }
    assert(!tag.load(L"^[^c]+?$") || !tag.simple); // it would end in front of the first line break
    const auto start=[](const wchar_t* p,std::regex_constants::syntax_option_type how=std::regex_constants::ECMAScript){
        const std::wregex r(p,how);
        return std::wstring(beginning(*reinterpret_cast<void* const*>(&r)));
    };
    assert(start(L"<\\?([^\\x00]*?)\\?>")==L"<?" && start(L"\\{(.+?)\\}")==L"{" && start(L"abc")==L"abc" && start(L"abc*")==L"ab");
    for(auto p:{L"a*b",L"a|b",L"(a)b",L"[ab]c",L"^a",L"",L".a",L"a?"})assert(start(p).empty());
    assert(start(L"abc",std::regex_constants::icase).empty() && beginning(nullptr).empty());
    printf("PASS: %zu control codes matched like std::wregex, %zu told not to\n",matched,never);
}
void testRectangles(ID3D11Device* dev){
    ComPtr<ID3D11DeviceContext> dc;
    dev->GetImmediateContext(&dc);
    D3D11_BUFFER_DESC d{160,D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ};
    ComPtr<ID3D11Buffer> stage;
    assert(SUCCEEDED(dev->CreateBuffer(&d,nullptr,&stage)));
    std::mt19937 random(5);
    Rectangles kept;
    std::vector<std::array<float,40>> all(300); // more than are kept
    for(auto& a:all)for(auto& f:a)f=float(random()%5);
    ID3D11Buffer* at{};
    for(int i=0;i<3000;i++){
        const auto& corners=all[i<1500?random()%all.size():random()%8];
        const UINT bytes=random()%2?160:112;
        assert(kept.put(dc.Get(),corners.data(),bytes,&at));
        const auto before=at;
        assert(kept.put(dc.Get(),corners.data(),bytes,&at) && at==before);
        D3D11_BUFFER_DESC now;
        at->GetDesc(&now);
        const D3D11_BOX part{0,0,0,bytes,1,1};
        dc->CopySubresourceRegion(stage.Get(),0,0,0,0,at,0,&part);
        D3D11_MAPPED_SUBRESOURCE m;
        assert(now.ByteWidth==bytes && SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)) && !memcmp(m.pData,corners.data(),bytes));
        dc->Unmap(stage.Get(),0);
    }
    assert(!kept.put(dc.Get(),all[0].data(),176,&at));
    kept.clear();
    assert(!at->Release()); // only ours is left
    puts("PASS: the corners of every rectangle are in the buffer it is drawn from");
}
// Stands for the host: a list whose drawing makes a new buffer each time, and the conversion of a material.
ComPtr<ID3D11DeviceContext> modelContext;
int hostDraws=0;
template<int skip>void hostDraw(ModelList* list){
    BYTE* v[2];
    memcpy(v,reinterpret_cast<BYTE*>(list)+8,sizeof v);
    const UINT count=UINT(v[1]-v[0])/40,stride=40-skip,offset=0;
    std::vector<BYTE> to(count*stride);
    for(UINT i=0;i<count;i++){
        memcpy(&to[i*stride],v[0]+i*40,12);
        memcpy(&to[i*stride+12],v[0]+i*40+12+skip,stride-12);
    }
    ComPtr<ID3D11Device> dev;
    modelContext->GetDevice(&dev);
    D3D11_BUFFER_DESC d{UINT(to.size()),D3D11_USAGE_DEFAULT,D3D11_BIND_VERTEX_BUFFER};
    D3D11_SUBRESOURCE_DATA data{to.data()};
    ComPtr<ID3D11Buffer> b;
    assert(SUCCEEDED(dev->CreateBuffer(&d,&data,&b)));
    modelContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    modelContext->IASetVertexBuffers(0,1,b.GetAddressOf(),&stride,&offset);
    modelContext->Draw(count,0);
    ++hostDraws;
}
void testModels(ID3D11Device* dev){
    dev->GetImmediateContext(&modelContext);
    ComPtr<ID3D11VertexShader> any; // the GPU hangs when it is told to draw without one
    assert(SUCCEEDED(dev->CreateVertexShader(quadCode,sizeof quadCode,nullptr,&any)));
    modelContext->VSSetShader(any.Get(),nullptr,0);
    const void* functions[25]{nullptr,nullptr,reinterpret_cast<const void*>(&hostDraw<12>),reinterpret_cast<const void*>(&hostDraw<0>)};
    const void* second[25]; // the kind of list with a picture
    memcpy(second,functions,sizeof second);
    struct HostVertex { float position[3],normal[3],rest[4]; };
    struct HostList { const void* const* table; std::vector<HostVertex> vertices; };
    static_assert(sizeof(HostList)==32);
    struct Material { std::vector<ModelVertex> vertices; BYTE rest[0x68-24]; };
    static_assert(sizeof(Material)==0x68);
    const auto convert=[](const ModelVertex* first,const ModelVertex* last,bool textured){
        std::vector<HostVertex> to;
        for(auto v=first;v!=last;v++){
            HostVertex h{{},{},{.25f,.5f,.75f,1}};
            memcpy(h.position,v->position,12);memcpy(h.normal,v->normal,12);
            if(textured){h.rest[0]=v->uv[0];h.rest[1]=v->uv[1];h.rest[2]=1;h.rest[3]=0;}
            to.push_back(h);
        }
        return to;
    };
    auto source=std::make_shared<std::vector<Material>>(4);
    float n=0;
    for(int m:{0,2,3})for(int i=0;i<(m==2?3:300);i++){
        ModelVertex v;
        for(auto& f:reinterpret_cast<float(&)[8]>(v))f=n++;
        (*source)[m].vertices.push_back(v);
    }
    Models models;
    const auto before=modelBytes.load();
    auto model=models.get(source,sizeof(Material));
    assert(model && models.get(source,sizeof(Material))==model && modelBytes>before);
    std::vector<BYTE> pictures[2];
    // The host draws the real model first, and ours has to be the same to its last vertex.
    for(const bool wrong:{true,false}){
        size_t at=0;
        for(int m:{0,2,3}){
            model->skipEmpty(at);
            const auto& v=(*source)[m].vertices;
            HostList whole{functions+1,convert(v.data(),v.data()+v.size(),false)};
            if(wrong)whole.vertices.back().normal[2]+=1;
            bool right=true;
            const auto mine=model->list(at,&whole,true,false,[]{return modelContext.Get();},right);
            assert(m==2?right && !mine:right==!wrong && !mine==wrong);
            at+=sizeof(Material);
        }
    }
    model->checked=true;
    for(int pass=0;pass<5;pass++){
        size_t at=0;
        auto part=static_cast<const Material*>(model->standIn[0]);
        assert(static_cast<const Material*>(model->standIn[1])==part+4);
        for(int m:{0,2,3}){
            model->skipEmpty(at);
            assert(at==m*sizeof(Material));
            const ModelVertex* range[2];
            memcpy(range,&part[m],sizeof range);
            assert(range[1]-range[0]==3 && part[1].vertices.empty());
            const bool textured=m==3 && pass>1; // the picture appears later
            // That is a new kind of list. The first one is only for its draw, and then the real model comes again.
            const bool real=pass==3;
            assert(real || model->checked);
            const auto& all=(*source)[m].vertices;
            HostList made{(textured?second:functions)+1,real?convert(all.data(),all.data()+all.size(),textured):convert(range[0],range[1],textured)};
            bool right=true;
            auto whole=model->list(at,&made,real,textured,[]{return modelContext.Get();},right);
            assert(right && !whole==(m==2) && (real || model->checked==!(textured && pass==2)));
            at+=sizeof(Material);
            if(!whole)continue;
            const auto expected=convert((*source)[m].vertices.data(),(*source)[m].vertices.data()+300,textured);
            BYTE* v[2];
            memcpy(v,static_cast<BYTE*>(whole.get())+8,sizeof v);
            assert(size_t(v[1]-v[0])==expected.size()*sizeof(HostVertex) && !memcmp(v[0],expected.data(),v[1]-v[0]));
            const auto table=*static_cast<void(***)(void*)>(whole.get());
            for(int which=1;which<3;which++){
                hostDraws=0;
                table[which](whole.get());
                // Made once for each list and drawing function.
                assert(hostDraws==(pass==0 || (textured && pass<4)));
                ComPtr<ID3D11Buffer> b;
                UINT stride{},offset{};
                modelContext->IAGetVertexBuffers(0,1,&b,&stride,&offset);
                D3D11_BUFFER_DESC d{};
                b->GetDesc(&d);
                assert(stride==(which==1?28u:40u) && !offset && d.ByteWidth==300*stride);
            }
        }
        if(pass==3)model->checked=true; // as after any draw of the real one
    }
    // A model the host has dropped goes when it has loaded another.
    const auto one=modelBytes.load();
    const auto copy=[&]{return std::make_shared<std::vector<Material>>(*source);};
    auto old=copy();
    assert(models.get(old,sizeof(Material)) && modelBytes>one);
    old.reset();
    auto next=copy();
    const auto two=modelBytes.load();
    assert(models.get(source,sizeof(Material))==model && models.get(next,sizeof(Material)) && modelBytes==two);
    next.reset();
    model.reset();
    source.reset(); // the host drops a model from its cache
    models.clear(false);
    assert(modelBytes==before);
    // Too large to keep: nothing is touched and the host draws as usual.
    auto huge=std::make_shared<std::vector<Material>>(1);
    (*huge)[0].vertices.resize(3);
    modelBytes+=mostModelBytes;
    assert(!models.get(huge,sizeof(Material)));
    modelBytes-=mostModelBytes;
    // Points after the last triangle are left out, or the buffer would not be known as the one for that many.
    auto odd=std::make_shared<std::vector<Material>>(1);
    (*odd)[0].vertices.resize(8);
    const auto shown=models.get(odd,sizeof(Material));
    const auto first=(*odd)[0].vertices.data();
    HostList plain{functions+1,convert(first,first+8,false)};
    bool right=true;
    const auto whole=shown->list(0,&plain,true,false,[]{return modelContext.Get();},right);
    BYTE* ends[2];
    memcpy(ends,static_cast<BYTE*>(whole.get())+8,sizeof ends);
    assert(right && ends[1]-ends[0]==6*sizeof(HostVertex));
    // Another kind of list takes as much again. Without room for it the one before goes.
    const auto single=modelBytes.load();
    HostList textured{second+1,convert(first,first+8,true)};
    assert(shown->list(0,&textured,true,true,[]{return modelContext.Get();},right) && right && modelBytes==single+8*perVertex);
    const void* third[25];
    memcpy(third,functions,sizeof third);
    HostList other{third+1,convert(first,first+8,false)};
    modelBytes+=mostModelBytes;
    assert(shown->list(0,&other,true,false,[]{return modelContext.Get();},right) && right && modelBytes==single+mostModelBytes);
    assert(shown->list(0,&other,true,false,[]{return modelContext.Get();},right) && modelBytes==single+mostModelBytes);
    modelBytes-=mostModelBytes;
    void* swapped[2]; // a broken model
    memcpy(swapped,(*huge).data(),sizeof swapped);std::swap(swapped[0],swapped[1]);
    memcpy(static_cast<void*>((*huge).data()),swapped,sizeof swapped);
    assert(!models.get(huge,sizeof(Material)));
    std::swap(swapped[0],swapped[1]);
    memcpy(static_cast<void*>((*huge).data()),swapped,sizeof swapped);
    modelContext->ClearState();modelContext->Flush();modelContext.Reset();
    puts("PASS: model vertices converted like the host, sent once and released with the model");
}
// The known functions, but one in four cannot be recognised by its body, and one in eight of all instructions differs.
template<int phase>struct Blurred:Known{
    static constexpr auto functions=[]{
        std::array<avihook::KnownFunction,std::size(Known::functions)> all{};
        for(size_t i=0;i<all.size();i++){
            all[i]=Known::functions[i];
            if(i%4==phase){all[i].exact=~all[i].exact;all[i].loose=0;}
        }
        return all;
    }();
    static constexpr auto tokens=[]{
        std::array<uint16_t,std::size(Known::tokens)> all{};
        uint32_t random=phase+1;
        for(size_t i=0;i<all.size();i++){
            random=random*1664525u+1013904223u;
            all[i]=random>>29?Known::tokens[i]:uint16_t(random>>8);
        }
        return all;
    }();
};
using avihook::See;
template<class... S>using Layout=typename host::Build::template Layout<S...>;
// A tolerant search may miss something, but whatever it returns has to be right.
template<int phase>void testGuesses(const nsb::Image& image,int& right,int& lost){
    using avihook::Match;
    using Guess=avihook::Build<Blurred<phase>>;
    host::Build::find(image,true);
    Guess::find(image);
    for(const auto& p:Known::places){
        const auto truth=host::Build::rva(p.name),guess=Guess::rva(p.name);
        assert(!guess || !truth || guess==truth);
        if(guess && Guess::match(p.name)==Match::similar)right++;
        lost+=truth && !guess;
    }
    const auto same=[](auto known,auto guessed){
        using A=decltype(known);using B=decltype(guessed);
        (void)A::template at<0x4c8>();(void)B::template at<0x4c8>();
        assert(!A::sound() || !B::sound() || A::template at<0x4c8>()==B::template at<0x4c8>());
    };
    same(Layout<See<0x28ba70,0x4a8>,See<0x28ba70,0x4e0>>{},typename Guess::template Layout<See<0x28ba70,0x4a8>,See<0x28ba70,0x4e0>>{});
}
constexpr std::pair<const char*,bool(*)(const nsb::Image&)> parts[]{{"display",display::hasAll},{"player",player::hasAll},
    {"shapes",shapes::hasAll},{"texts",texts::hasAll},{"patterns",patterns::hasAll},{"tags",tags::hasAll},{"blending",blending::hasAll},
    {"buffers",buffers::hasAll},{"sizes",sizes::hasAll},{"lending",lending::hasAll},{"shaders",shaders::hasAll},{"movies",movies::hasAll},
    {"reads",reads::hasAll},{"blocks",blocks::hasAll},{"stills",stills::hasAll},{"vertices",vertices::hasAll},{"models",[](const nsb::Image& host){
        if(!models::hasAll(host))return false;
        for(const auto& f:avihook::functions(host))if(f.BeginAddress==host::Build::rva(0x1e7090))return materialSize(f.EndAddress-f.BeginAddress)!=0; // as in models::install()
        return false;
    }},{"scene",scene::hasAll}};
// For newhost.py: what works with a build. 0 if everything does, 1 if similar functions are needed for that, 2 if it does not.
int report(const wchar_t* file){
    using Build=host::Build;
    const auto image=nsb::Image::fromFile(file);
    if(!image || image->size()>sizeof running)return puts("not a build of AviUtl2"),3;
    memcpy(running,image->at(0),image->size());
    int worst=0;
    for(const bool strict:{true,false}){
        Build::find(*image,strict);
        std::string missing;
        for(const auto& [name,all]:parts)if(!all(*image))missing+=std::string(" ")+name;
        printf("%s: %s%s\n",strict?"functions that are the same":"with similar functions",missing.empty()?"everything works":"does not work:",missing.c_str());
        if(!missing.empty())worst=strict?1:2;
        else if(!strict && worst)worst=1;
    }
    const std::pair<const char*,avihook::Match> kinds[]{{"structure has changed",avihook::Match::loose},{"only similar",avihook::Match::similar},{"not found",avihook::Match::none}};
    for(const auto& [what,how]:kinds)if(const auto found=Build::functions(how);!found.empty()){
        printf("%s:",what);
        for(const auto name:found)printf(" %#x",name);
        puts("");
    }
    return worst;
}
// The builds kept next to AviHook: everything has to be found in the ones that are supported. Structures have grown
// twice in them, so where their members went is known.
void testBuilds(){
    namespace fs=std::filesystem;
    using Build=host::Build;
    using avihook::Match;
    using Movie=Layout<See<0x1b9570,0xc0>>;
    using Player=Layout<See<0x28ba70,0x3a8>,See<0x28ba70,0x4c0>,See<0x28ba70,0x4e0>>;
    using Mixed=Layout<See<0x28ba70,0x3a8>,See<0x28ba70,0x4c0>>;
    wchar_t given[1024]{};
    const auto n=GetEnvironmentVariableW(L"AVIHOOK_VERSIONS",given,1024);
    const fs::path versions=n && n<1024?given:L"../../AviHook/versions";
    std::error_code e;
    if(n || fs::exists(versions,e))for(const auto version:{"2.1.21","2.1.21a","2.1.22","2.1.23","2.1.24","2.1.25"}) // as in the README
        if(!fs::exists(versions/version/"aviutl2.exe",e)){printf("FAIL: there is no AviUtl2 %s to try\n",version);exit(1);}
    int supported=0,older=0,right=0,lost=0;
    for(auto& folder:fs::directory_iterator(versions,e)){
        const auto image=nsb::Image::fromFile((folder.path()/"aviutl2.exe").c_str());
        if(!image)continue;
        const auto version=folder.path().filename().string();
        testGuesses<0>(*image,right,lost);testGuesses<1>(*image,right,lost);testGuesses<2>(*image,right,lost);testGuesses<3>(*image,right,lost);
        Build::find(*image,true);
        assert(Build::functions(Match::none).empty()==(version>="2.1.21"));
        if(version<"2.1.21"){
            older++;
            // The rest is not lost with them. In all others that have changed it is only where members are.
            for(const auto gone:Build::functions(Match::none))assert(gone==0x12c6e0 || gone==0x28ac60);
            if(version.starts_with("2.1.18")){
                assert(Build::match(0x28ba70)==Match::loose);
                assert(Player::sound() && Player::at<0x3a8>()==0x3a8 && Player::at<0x4c8>()==0x478 && Player::at<0x4e0>()==0x490);
                (void)Mixed::at<0x400>(); // somewhere between the members that moved and those that did not
                assert(!Mixed::sound());
            }
            Build::find(*image);
            assert(Build::functions(Match::none).empty()); // with guesses nothing is missing
            continue;
        }
        supported++;
        assert(image->size()<=sizeof running);
        memcpy(running,image->at(0),image->size());
        for(const auto& [name,all]:parts)if(!all(*image)){printf("FAIL: %s does not work with %s\n",name,version.c_str());exit(1);}
        const bool grown=version>="2.1.24";
        assert((Build::match(0x1b9570)==Match::loose)==grown && Movie::sound() && Movie::at<0xc0>()==(grown?0xd0u:0xc0u));
        assert(Player::sound() && Player::at<0x4c8>()==0x4c8);
        if(grown){
            // If a function is gone, nothing else may take its place, but for the two that are declared sure.
            // These two stop what needs them.
            auto edited=image->copy();
            std::vector<std::span<const uint8_t>> bodies;
            for(const auto& f:Known::functions)bodies.push_back(Build::body(f.name));
            for(size_t i=0;i<bodies.size();i++){
                const auto code=bodies[i];
                assert(!code.empty());
                const auto at=uint32_t(code.data()-running);
                memset(const_cast<uint8_t*>(edited.at(at)),0x90,code.size());
                Build::find(edited);
                if(const auto name=Known::functions[i].name;!Build::body(name).empty()){
                    assert(name==0x1f7d80 || name==0x29b930);
                    memcpy(running,edited.at(0),edited.size());
                    assert(!(name==0x1f7d80?texts::hasAll:shapes::hasAll)(edited));
                    memcpy(running,image->at(0),image->size());
                }
                memcpy(const_cast<uint8_t*>(edited.at(at)),image->at(at),code.size());
            }
            Build::find(*image,true);
        }
        if(version!="2.1.22")continue;
        assert(std::all_of(std::begin(Known::places),std::end(Known::places),[](auto& p){return Build::rva(p.name)==p.name;}));
        // A changed instruction takes this function away and no other. A changed member is found again.
        auto edited=image->copy();
        const auto byte=[&](uint32_t at)->uint8_t&{return const_cast<uint8_t&>(*edited.at(at));};
        byte(0x1b9570+0x3b)^=1; // mov rsi,[rdi+0xc0]
        Build::find(edited,true);
        assert(Build::functions(Match::none)==std::vector<uint32_t>{0x1b9570} && !Build::rva(0x1b9570) && !Movie::sound());
        byte(0x1b9570+0x3b)^=1;
        // Similar enough to be used all the same, if it is not refused. Who uses it is told, and nobody does if memory holds other code.
        byte(0x1b9570+0x60)^=1; // je
        memcpy(running,edited.at(0),edited.size());
        Build::find(edited);
        Build::guessesUsed();
        assert(Build::match(0x1b9570)==Match::similar && stills::hasAll(edited) && Build::guessesUsed().empty());
        assert(movies::hasAll(edited) && Build::guessesUsed()==std::vector<uint32_t>{0x1b9570});
        running[0x1b9570+0x90]^=1;
        assert(!movies::hasAll(edited));
        running[0x1b9570+0x90]^=1;
        const uint32_t refused[]{0x1b9570};
        Build::find(edited,false,refused);
        assert(Build::functions(Match::none)==std::vector<uint32_t>{0x1b9570} && !movies::hasAll(edited));
        byte(0x1b9570+0x60)^=1;
        byte(0x1b9570+0x3e)=0xe8;
        Build::find(edited,true);
        assert(Build::match(0x1b9570)==Match::loose && Movie::sound() && Movie::at<0xc0>()==0xe8);
        assert(Build::functions(Match::none).empty() && Build::functions(Match::loose).size()==1);
        // How large a material is follows from the size of the function that draws a model, so an unknown one stops that part.
        edited=image->copy();
        for(const auto& f:avihook::functions(edited))if(f.BeginAddress==0x1e7090)const_cast<RUNTIME_FUNCTION&>(f).EndAddress--;
        memcpy(running,edited.at(0),edited.size());
        Build::find(edited,true);
        for(const auto& [name,all]:parts)assert(all(edited)!=(name==std::string_view("models")));
    }
    printf("%s: %d AviUtl2 builds resolved, %d older ones in part\n",supported?"PASS":"SKIP",supported,older);
    printf("%s: %d places guessed right, %d not found, none wrong\n",supported?"PASS":"SKIP",right,lost);
    assert(!supported || right>lost*3);
}
// A script kept in parsed form has to do what a freshly parsed one does.
template<int library>void testScripts(const wchar_t* file){
    using scripts::lua_State;
    using Kept=scripts::Scripts<library>;
    const auto m=LoadLibraryW((L"..\\PreviewTrial\\"+std::wstring(file)).c_str());
    if(!m){printf("SKIP: no %ls in PreviewTrial\n",file);return;}
    const auto f=[&]<class T>(T*& to,const char* name){to=reinterpret_cast<T*>(GetProcAddress(m,name));assert(to);};
    lua_State*(*open)();void(*libs)(lua_State*);int(*pcall)(lua_State*,int,int,int);const char*(*str)(lua_State*,int,size_t*);void(*top)(lua_State*,int);void(*close)(lua_State*);
    f(open,"luaL_newstate");f(libs,"luaL_openlibs");f(pcall,"lua_pcall");f(str,"lua_tolstring");f(top,"lua_settop");f(close,"lua_close");f(scripts::original::loadString<library>,"luaL_loadstring");
    assert(scripts::hasAll<library>(m));
    const auto run=[&](lua_State* L,const std::string& s,bool keep){
        top(L,0);
        std::string out=(keep?Kept::get(L,s.c_str()):scripts::original::loadString<library>(L,s.c_str()))?"parse ":pcall(L,0,1,0)?"run ":"ok ";
        const auto r=str(L,-1,nullptr);
        return out+(r?r:"nil");
    };
    const auto settings=[](int i){
        char s[200];
        sprintf_s(s,"local a=%f;local t=\"x;\\\"%d\";local on=%s;local b=%f;",i*.37-1,0,i%2?"true":"false",1e6/(i+3));
        return std::string(s);
    };
    const char* scripts[]={
        "return a..'|'..t..'|'..tostring(on)..'|'..b..'|'..select('#',...)",
        "a=a+1 local list={1,2,{3}} list[3][1]=list[3][1]+a return list[3][1]..#t",
        "count=(count or 0)+1 return count..','..a",
        "local up=0 local function g() up=up+1 return up end g() return g()+b",
        "local print=print setfenv(1,{tostring=tostring}) return tostring(a)..tostring(math)",
        "\n\nerror('at '..a)","\n return nothing.here","return a b c",
        "local s=0 for i=1,300 do s=s+math.sin(i*a)*b end return string.format('%.17g',s)",
    };
    const auto L=open(),R=open();
    libs(L);libs(R);
    for(auto script:scripts)for(int i=0;i<200;i++){
        const auto s=settings(i)+script;
        auto x=run(L,s,true),y=run(R,s,false);
        if(x!=y){ // a message names its source by the first line, which has the settings of the first time
            const auto line=[](const std::string& e){return e.substr(std::min(e.find("...\"]"),e.size()));};
            assert(x.starts_with("run ") && line(x)==line(y));
        }
    }
    assert(Kept::reused>1500 && Kept::parsed<250); // the one that does not parse is tried every time
    assert(run(L,"local a=1.0;local a=2.0;return a",true)==run(R,"local a=1.0;local a=2.0;return a",false));
    // Settings without a value and tables of constants do not keep the numbers after them from moving.
    const auto parses=[&](const std::string& before,const char* script){
        const auto from=Kept::parsed.load();
        for(int i=0;i<20;i++){
            const auto s="local n="+std::to_string(i)+";"+before+"local a="+std::to_string(i*.5)+";"+script;
            assert(run(L,s,true)==run(R,s,false));
        }
        return Kept::parsed-from;
    };
    assert(parses("local c=nil;","return tostring(c)..n..a")==2);
    assert(parses("local t={};local u={1,-2.5,{0xff,.5,1e3},nil,true};","u[1]=u[1]+1 return #t..u[1]..u[2]..u[3][1]..u[3][2]..u[3][3]..a")==2);
    assert(parses("local g={{col=0xff8000,pos=0.000000},{col=nil,pos=1.000000}};","return g[1].col..tostring(g[2].col)..g[2].pos..a")==2);
    // What a table takes from elsewhere depends on the order, and a comment hides what follows.
    assert(parses("local t={a};","return tostring(t[1])..a")==20);
    assert(parses("local t={x=a,y=n};","return tostring(t.x)..t.y..a")==20);
    assert(parses("local t={math.abs(-n)};","return t[1]..a")==20);
    assert(parses("local t={a==nil};","return tostring(t[1])..a")==20);
    assert(parses("local t={\"}\"};","return t[1]..a")==20);
    assert(parses("local t={1,--2};","\n} return #t")==20);
    assert(parses("local t={1;","return a")==20);
    // Numbers in every form, and a last one that is no number. Not with a 0 before them, as lua.dll takes -0 for the same.
    for(auto n:{"1.","007","1e5","-0","-0.000000","0.1","-12.345678","123456789012345","1234567890123456","12345678901234567","0.12345678901234","0.12345678901234567","9007199254740993","1e400","0x10","3.14159265358979","-2.5e-3","1.5.2"})
        for(int i=1;i<5;i++){const auto s="local z="+std::to_string(i)+";local a="+std::string(n)+";return string.format('%.17g',a)..z";assert(run(L,s,true)==run(R,s,false));}
    // Sources of every length up to the end of a page that cannot be read past, and others that differ in one character.
    std::mt19937 random(9);
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const size_t page=system.dwPageSize;
    const auto pages=static_cast<char*>(VirtualAlloc(nullptr,page*2,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    DWORD before;
    assert(pages && VirtualProtect(pages+page,page,PAGE_NOACCESS,&before));
    const auto atEnd=[&](const std::string& s){
        const auto p=pages+page-s.size()-1;
        memcpy(p,s.c_str(),s.size()+1);
        top(L,0);
        assert(!Kept::get(L,p) && !pcall(L,0,1,0));
        return std::string(str(L,-1,nullptr));
    };
    for(int n=0;n<300;n++){
        const std::string s="local a=1.5;return a..'"+std::string(n,'x');
        for(int i=0;i<3;i++)assert(atEnd(s+"'")=="1.5"+std::string(n,'x'));
        assert(atEnd(s+"y'")=="1.5"+std::string(n,'x')+"y");
        if(n){auto other=s;other[s.size()-1-random()%n]='z';assert(atEnd(other+"'").find('z')!=std::string::npos);}
    }
    VirtualFree(pages,0,MEM_RELEASE);
    Kept::forget(L);close(L);
    // Many that differ only at the end of a long path are told apart at once, and none is parsed again.
    scripts::ScriptText one,two;
    const auto path="local a=1.5;local file=\""+std::string(200,'x');
    const std::string first=path+"1\";return file..a",other=path+"2\";return file..a";
    one.read(first.c_str());two.read(other.c_str());
    assert(one.hash()!=two.hash());
    for(int round=0;round<3;round++){
        const auto from=Kept::parsed.load();
        for(int i=0;i<600;i++){const auto s=path+std::to_string(i)+"\";return file..a";assert(run(R,s,true)==run(R,s,false));}
        assert(Kept::parsed-from==(round<2?600:0));
    }
    for(int i=0;i<1100;i++)for(int j=0;j<2;j++){const auto s="local a=1.5;return a+"+std::to_string(i);assert(run(R,s,true)==run(R,s,false));} // more than are kept
    Kept::forget(R);close(R);
    printf("PASS: scripts run from their parsed form with the settings of each time in %ls\n",file);
}
#ifdef PREVIEW_BENCH
// The benchmark's own instruments: they must see every command, leave the context as it was and follow the GPU.
void testTrace(ID3D11Device* dev){
    namespace fs=std::filesystem;
    ComPtr<ID3D11DeviceContext> dc;
    dev->GetImmediateContext(&dc);
    D3D11_TEXTURE2D_DESC d{64,32,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture2D> from,to;ComPtr<ID3D11RenderTargetView> target;ComPtr<ID3D11ShaderResourceView> view;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&from)) && SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&to)));
    assert(SUCCEEDED(dev->CreateRenderTargetView(to.Get(),nullptr,&target)) && SUCCEEDED(dev->CreateShaderResourceView(from.Get(),nullptr,&view)));
    preview::Blit blit;
    assert(blit.init(dev));
    const auto file=fs::temp_directory_path()/"DirectPreview-trace-test.csv";
    const auto read=[&]{std::ifstream f(file);return std::string(std::istreambuf_iterator<char>(f),{});};
    const auto methods=*reinterpret_cast<void**>(dc.Get());
    for(bool counts:{false,true}){
        preview::commands.start(dc.Get(),counts,1e9);
        assert(*reinterpret_cast<void**>(dc.Get())!=methods);
        for(int i=0;i<40;i++){
            preview::commands.frame();
            blit.draw(dc.Get(),target.Get(),view.Get(),64,32,{0,0,64,32});
            dc->OMSetRenderTargets(0,nullptr,nullptr);
            dc->CopyResource(from.Get(),to.Get());
            dc->Flush();Sleep(1);
        }
        preview::commands.save(file);
        assert(*reinterpret_cast<void**>(dc.Get())==methods);
        const auto text=read();
        const auto draw=text.find("Draw shader"),copy=text.find("CopyResource 64x32 format 28 <- 64x32 format 28");
        assert(draw!=text.npos && copy!=text.npos);
        double calls=0,gpu=0,cpu=0,pixels=0;
        assert(sscanf_s(text.c_str()+text.rfind('\n',draw)+1,"%lf,%lf,%lf,%lf",&calls,&gpu,&cpu,&pixels)==4);
        assert(calls>.9 && calls<1.1 && cpu>0 && (counts?std::abs(pixels/calls-64*32)<1:gpu>0));
    }
    preview::Queue q;
    assert(q.init(dev,64,32));
    preview::timeline.start();
    if(q.fence)for(int i=0;i<3;i++){assert(SUCCEEDED(q.marker->Signal(q.fence.Get(),++q.pushed)));dc->Flush();preview::timeline.follow(q.fence.Get(),q.pushed,i);}
    Sleep(50);
    preview::timeline.save(file);
    preview::timeline.add("late");
    const auto text=read();
    assert(!q.fence || (text.find("gpu_done,0,")!=text.npos && text.find("gpu_done,2,")!=text.npos));
    std::error_code e;
    fs::remove(file,e);
    puts("PASS: commands counted and timed without changing the context, and the GPU followed");
}
#endif
// When the UI thread looks at the pictures again, and that sound which starts anew does not move the clock.
void testShowTime(){
    using preview::nextLook;
    const double period=0.015;
    // It comes just before the picture is due, and never later than the host would have come.
    assert(std::abs(nextLook(0.0042,period)-0.0037)<1e-9);
    assert(nextLook(0.3,period)==period);
    // Late pictures follow at once, but the messages of the window get their turn in between.
    assert(nextLook(-0.2,period)==0.0005 && nextLook(0,period)==0.0005 && nextLook(0.0006,period)==0.0005);
    // Without a picture it asks again soon: the next one may be late already.
    assert(nextLook({},period)==0.002);
    // Soon, to show a picture once the GPU has finished it.
    assert(nextLook(0.3,period,true)==0.0005 && nextLook({},period,true)==0.0005);
    // At 240 fps the host has to be called 60 times a second at least, since it orders four pieces of sound each time.
    for(double fps:{24.,30.,60.,120.,240.}){
        double now=0,frame=1;
        int looks=0;
        while(now<1){
            now+=nextLook(frame/fps-now,period);
            ++looks;
            while(frame/fps<=now+0.001)++frame;
        }
        assert(looks*4>=fps*1.05 && looks>=60);
    }
    preview::StartGate gate;
    assert(!gate.hold(-0.3,0) && !gate.hold(-0.1,0));  // filling the queue: the host may begin early
    assert(!gate.hold(0.01,0) && !gate.hold(1.5,0));
    assert(gate.hold(1.51,2.5) && gate.hold(2.4,2.5)); // the sound broke off and starts anew at 2.5
    assert(!gate.hold(2.6,2.5));
    assert(!gate.hold(0.7,1));                         // looped, or played from elsewhere: a start again
    using preview::soundPieces;
    assert(soundPieces(24,1)==1 && soundPieces(30,1)==1 && soundPieces(60000./1001,1)==2 && soundPieces(60,1)==2);
    for(double speed:{0.5,1.,2.,4.})for(double fps:{60.,120.,144.,240.}){
        const auto pieces=soundPieces(fps,speed);
        assert(64*pieces/(fps*speed)>=2 || pieces==64);
        assert(pieces==1 || 64*(pieces-1)/(fps*speed)<2);
    }
    puts("PASS: pictures are looked for in time, and sound that starts anew leaves the clock alone");
}
// The queue and the window go by their destructors, on the thread of the window and on the one that hears of the end.
void testTeardown(ID3D11Device* dev){
    const auto parent=CreateWindowExW(0,L"STATIC",L"",WS_OVERLAPPEDWINDOW,0,0,400,300,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    const D3D11_TEXTURE2D_DESC d{320,240,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture2D> picture;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&picture)));
    for(const bool elsewhere:{false,true}){
        struct Playback { Queue queue; Screen screen; }; // in the order of display::Playback
        std::optional<Playback> play{std::in_place};
        int key{};
        assert(play->queue.init(dev,320,240) && sent(play->queue,play->queue.claim(),&key,picture.Get()));
        auto& screen=play->screen;
        assert(screen.draw(play->queue,*play->queue.find(&key),parent,{0,0,320,240},{0,0,320,240}));
        const auto child=screen.child;
        // It shows only with present(), which the next picture calls if nobody has.
        assert(screen.waits && !(GetWindowLongW(child,GWL_STYLE)&WS_VISIBLE) && !play->queue.find(&key));
        // It must not paint a background of its own, which would flash up before the picture.
        const auto memory=CreateCompatibleDC(nullptr);
        const auto bitmap=CreateBitmap(4,4,1,32,nullptr);
        const auto before=SelectObject(memory,bitmap);
        SetPixel(memory,1,1,RGB(1,2,3));
        SendMessageW(child,WM_ERASEBKGND,WPARAM(memory),0);
        SendMessageW(child,WM_PRINTCLIENT,WPARAM(memory),PRF_CLIENT|PRF_ERASEBKGND);
        assert(GetPixel(memory,1,1)==RGB(1,2,3));
        SelectObject(memory,before);DeleteObject(bitmap);DeleteDC(memory);
        screen.finished.wait();
        assert(screen.finished.passed() && screen.present() && !screen.waits && GetWindowLongW(child,GWL_STYLE)&WS_VISIBLE);
        for(int i=0;i<3;i++){
            assert(sent(play->queue,play->queue.claim(),&key,picture.Get()));
            assert(screen.draw(play->queue,*play->queue.find(&key),parent,{0,0,320-i*20,240},{0,0,320-i*20,240}) && screen.waits);
        }
        assert(screen.bounds.w==300); // the second one, not yet the third
        // One without room in the queue comes from the memory of the CPU, into the same window and without hiding it.
        std::vector<UINT> pixels(330*240); // rows with room at their end
        for(UINT i=0;i<pixels.size();i++)pixels[i]=0xff000000|i;
        assert(screen.draw(play->queue,pixels.data(),330*4,320,240,parent,{0,0,320,240}) && screen.waits && screen.finished.passed());
        assert(screen.child==child && screen.bounds.w==280 && GetWindowLongW(child,GWL_STYLE)&WS_VISIBLE); // the third one came first
        {
            ComPtr<ID3D11Resource> back;
            ComPtr<ID3D11Texture2D> stage;
            auto t=d;
            t.Usage=D3D11_USAGE_STAGING;t.BindFlags=0;t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            screen.target->GetResource(&back);
            assert(SUCCEEDED(play->queue.dst->CreateTexture2D(&t,nullptr,&stage)));
            play->queue.screen->CopyResource(stage.Get(),back.Get());
            D3D11_MAPPED_SUBRESOURCE m{};
            assert(SUCCEEDED(play->queue.screen->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
            for(UINT y=0;y<240;y++)assert(!memcmp(pixels.data()+330*y,static_cast<BYTE*>(m.pData)+m.RowPitch*y,320*4));
            play->queue.screen->Unmap(stage.Get(),0);
        }
        assert(screen.present() && screen.child==child && screen.bounds.w==320);
        ComPtr<ID3D11Device> own=play->queue.dst;
        const auto end=[&]{play.emplace();};
        if(elsewhere)std::thread(end).join();else end();
        assert(!play->screen.child && !play->queue.dst && !!IsWindow(child)==elsewhere); // else with the next message
        for(MSG m;PeekMessageW(&m,nullptr,0,0,PM_REMOVE);)DispatchMessageW(&m);
        assert(!IsWindow(child));
        const auto device=own.Detach();
        assert(!device->Release()); // nothing holds on to the window's back buffer
    }
    DestroyWindow(parent);
    puts("PASS: the end of a playback takes its window and its device with it");
}
int wmain(int argc,wchar_t** argv){
    if(argc>1)return report(argv[1]);
    testShowTime();
    testBuilds();
    testTags();
    testOutlines();
    testLanding();
    testScripts<0>(L"luaJIT.dll");testScripts<1>(L"lua.dll");
    testRoom();
    testShaders();
    ComPtr<ID3D11Device> dev;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,nullptr)));
    testQueue(dev.Get());
    testTeardown(dev.Get());
    testResize(dev.Get());
    testTextures(dev.Get());
    BENCH(testTrace(dev.Get());)
    testFigures(dev.Get());
    testOddFootprint(dev.Get());
    testBlit(dev.Get());
    testTexts(dev.Get());
    testModels(dev.Get());
    testRectangles(dev.Get());
    assert(dev->GetDeviceRemovedReason()==S_OK);
}
