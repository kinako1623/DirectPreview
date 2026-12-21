#include "present.h"
#include "figures.h"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace preview;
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
    for(UINT pass=0;pass<12;++pass){
        auto key=&keys[pass%4];
        for(UINT j=0;j<input.size();j++)input[j]=0xff000000|(j+pass*100000);
        q.encoder->UpdateSubresource(src.Get(),0,nullptr,input.data(),320*4,0);
        q.forget(key);
        assert(q.push(q.claim(),key,src.Get()));
        if(pass==1)continue;
        auto f=q.find(key);
        assert(f && f->consumer->AcquireSync(1,500)==S_OK);
        q.screen->CopyResource(stage.Get(),f->read.Get());
        assert(SUCCEEDED(f->consumer->ReleaseSync(0)));f->key=nullptr;
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(q.screen->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
        for(UINT y=0;y<240;y++)assert(!memcmp(input.data()+320*y,static_cast<BYTE*>(m.pData)+m.RowPitch*y,320*4));
        q.screen->Unmap(stage.Get(),0);
        assert(!q.find(key));
    }
    puts("PASS: separate D3D11 devices, shared RGBA, skipped frame, reuse and fit");
    Queue large;
    assert(large.init(dev,3840,2160));
    assert(large.storedW==3840 && large.storedH==2160);
    d.Width=3840;d.Height=2160;d.Usage=D3D11_USAGE_DEFAULT;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE;d.CPUAccessFlags=0;
    input.assign(3840*2160,0xff3281c9);
    D3D11_SUBRESOURCE_DATA data{input.data(),4*3840,0};
    assert(SUCCEEDED(dev->CreateTexture2D(&d,&data,&src)));
    auto early=large.claim();
    assert(large.push(early,keys+1,src.Get()));
    assert(large.init(dev,3840,2160,{0,0,640,480}));
    assert(large.storedW==640 && large.storedH==360);
    assert(large.push(large.claim(),keys,src.Get()));
    assert(large.peakBytes==(3840*2160+640*360)*4);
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
        assert(q.push(f,&keys[k],src.Get()));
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
void testProxy(ID3D11Device* dev){
    Queue q;
    Rect box{0,0,80,45};
    int key{};
    q.selectScene(3);
    assert(q.init(dev,320,180,box));
    D3D11_TEXTURE2D_DESC d{320,180,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture2D> src;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&src)));
    auto f=q.claim();
    assert(q.push(f,&key,src.Get()));
    f->number=41;f->generation=q.generation;
    for(int i=0;i<4;i++){
        assert(f->consumer->AcquireSync(f->replay?0:1,500)==S_OK);
        assert(SUCCEEDED(f->consumer->ReleaseSync(0)));
        f->key=nullptr;
        assert(q.retain(*f,box));
        q.finish();
        assert(q.proxyBytes==80*45*4 && q.proxies.size()==1);
        assert(!q.take(4,41,box,&key) && !q.take(3,42,box,&key));
        assert(!q.take(3,41,{0,0,160,90},&key));
        assert(q.take(3,41,box,&key));
        assert(q.proxyBytes==0 && q.proxies.empty());
        f=q.find(&key);
        assert(f && f->replay);
    }
    q.invalidate();
    f->key=nullptr;
    assert(!q.retain(*f,box));
    q.finish();
    assert(!q.dst && q.proxies.empty());
    puts("PASS: proxy replay, scene, time, size and edit invalidation");
}
void testOddFootprint(ID3D11Device* dev){
    // 1920 -> 716 has a non-integer footprint: the 2x2 bilinear taps must match the exact area average.
    Queue q;
    constexpr UINT w=1920,h=1080;
    std::vector<UINT> pixels(w*h);
    for(UINT y=0;y<h;y++)for(UINT x=0;x<w;x++)pixels[y*w+x]=x%3==0?0xffffffff:0xff000000;
    D3D11_TEXTURE2D_DESC d{w,h,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    D3D11_SUBRESOURCE_DATA data{pixels.data(),4*w,0};
    ComPtr<ID3D11Texture2D> src,stage;
    assert(SUCCEEDED(dev->CreateTexture2D(&d,&data,&src)));
    assert(q.init(dev,w,h,{0,0,737,403}) && q.storedW==716 && q.storedH==403);
    int key{};
    assert(q.push(q.claim(),&key,src.Get()));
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
    puts("PASS: non-integer footprint matches the exact area average");
}
void testFigures(ID3D11Device* dev){
    FigurePainter painter;
    ComPtr<ID3D11DeviceContext> dc;
    dev->GetImmediateContext(&dc);
    float color[4]{1,0,0,1};
    Outline polygon(9,9,color);
    polygon.BeginFigure({0,0},D2D1_FIGURE_BEGIN_FILLED);
    D2D1_POINT_2F triangle[]={{8,0},{0,8}};
    polygon.AddLines(triangle,2);
    polygon.EndFigure(D2D1_FIGURE_END_CLOSED);
    assert(SUCCEEDED(polygon.Close()));
    ComPtr<ID3D11Texture2D> stage;
    D3D11_TEXTURE2D_DESC d{9,9,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ};
    assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&stage)));
    for(int i=0;i<2;i++){
        polygon.data.color[0]=float(1-i);
        assert(painter.paint(dc.Get(),polygon.data));
        D3D11_BOX box{0,0,0,9,9,1};
        dc->CopySubresourceRegion(stage.Get(),0,0,0,0,painter.target.Get(),0,&box);
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
        for(UINT y=0;y<9;y++)for(UINT x=0;x<9;x++){
            auto p=reinterpret_cast<const WORD*>(static_cast<BYTE*>(m.pData)+y*m.RowPitch)+4*x;
            WORD alpha=x+y<7?0x3c00:x+y==7?0x3800:0;
            assert(p[3]==alpha && p[0]==(i?0:alpha) && !p[1] && !p[2]);
        }
        dc->Unmap(stage.Get(),0);
    }
    // Split the vertical side into many edges. The 9th row uses another band.
    for(UINT count:{24u,25u,127u,128u,129u,255u,256u}){
        Outline split(9,9,color);
        split.BeginFigure({0,0},D2D1_FIGURE_BEGIN_FILLED);
        D2D1_POINT_2F corner{9,0};
        split.AddLines(&corner,1);
        for(UINT j=1;j<count;++j){
            D2D1_POINT_2F p{9,9.f*j/(count-1)};
            split.AddLines(&p,1);
        }
        corner={0,9};
        split.AddLines(&corner,1);
        split.EndFigure(D2D1_FIGURE_END_CLOSED);
        assert(SUCCEEDED(split.Close()) && split.data.count==count);
        assert(painter.paint(dc.Get(),split.data));
        D3D11_BOX box{0,0,0,9,9,1};
        dc->CopySubresourceRegion(stage.Get(),0,0,0,0,painter.target.Get(),0,&box);
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
        for(UINT y=0;y<9;y++)for(UINT x=0;x<9;x++){
            auto p=reinterpret_cast<const WORD*>(static_cast<BYTE*>(m.pData)+y*m.RowPitch)+4*x;
            assert(p[0]==0x3c00 && p[3]==0x3c00);
        }
        dc->Unmap(stage.Get(),0);
    }
    assert(painter.capacity==128);
    FigurePainter host;
    assert(host.init(dev,9));
    UINT first=16,count=16;
    dc->CSSetShader(host.shader.Get(),nullptr,0);
    host.immediate->CSSetConstantBuffers1(0,1,host.params.GetAddressOf(),&first,&count);
    dc->CSSetUnorderedAccessViews(0,1,host.view.GetAddressOf(),nullptr);
    polygon.data.width=257;
    assert(painter.paint(dc.Get(),polygon.data) && painter.capacity==512);
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11UnorderedAccessView> view;
    UINT offset=0,length=0;
    host.immediate->CSGetConstantBuffers1(0,1,&buffer,&offset,&length);
    dc->CSGetShader(&shader,nullptr,nullptr);
    dc->CSGetUnorderedAccessViews(0,1,&view);
    assert(shader==host.shader && buffer==host.params && view==host.view && offset==first && length==count);
    dc->ClearState();
    polygon.BeginFigure({1,1},D2D1_FIGURE_BEGIN_FILLED);
    assert(FAILED(polygon.Close()));
    polygon.data.width=1025;
    assert(!painter.paint(dc.Get(),polygon.data));
    puts("PASS: GPU coverage, fresh color, adaptive target, CS state restoration and fallback");
}
int main(){
    ComPtr<ID3D11Device> dev;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,nullptr)));
    testQueue(dev.Get());
    testResize(dev.Get());
    testProxy(dev.Get());
    testFigures(dev.Get());
    testOddFootprint(dev.Get());
}
