#include <windows.h>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <vector>
#include <array>
#include <cmath>
#include <d2d1.h>
#include <d3d11_1.h>
#include <wrl/client.h>
namespace reference {
#include "ref/figures.h"
}
#include "quad.h"
#include "figures.h"
using Microsoft::WRL::ComPtr;
ComPtr<ID3D11Device> dev;
ComPtr<ID3D11DeviceContext> dc;
template<class T> void read(ID3D11Query* q,T& data){
    HRESULT h;
    while((h=dc->GetData(q,&data,sizeof data,0))==S_FALSE)Sleep(1);
    assert(h==S_OK);
}
template<class P,class D> double measure(P& p,D& data,int n){
    ComPtr<ID3D11Query> a,b,c;
    D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT};
    assert(SUCCEEDED(dev->CreateQuery(&desc,&a)));
    desc.Query=D3D11_QUERY_TIMESTAMP;
    assert(SUCCEEDED(dev->CreateQuery(&desc,&b)) && SUCCEEDED(dev->CreateQuery(&desc,&c)));
    dc->Begin(a.Get());dc->End(b.Get());
    for(int i=0;i<n;i++)assert(p.paint(dc.Get(),data));
    dc->End(c.Get());dc->End(a.Get());
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT freq{};
    UINT64 t0,t1;
    read(a.Get(),freq);read(b.Get(),t0);read(c.Get(),t1);
    assert(!freq.Disjoint);
    return double(t1-t0)*1e6/freq.Frequency/n;
}
// Above the former budget, use the original unculled shader as an independent
// reference for the coverage math. These were Direct2D draws in the host.
void allEdges(reference::preview::FigurePainter& p,const reference::preview::ShapeData& data){
    assert(p.init(dev.Get(),std::max(data.width,data.height)));
    D3D11_MAPPED_SUBRESOURCE map{};
    assert(SUCCEEDED(dc->Map(p.params.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&map)));
    memcpy(map.pData,&data,offsetof(reference::preview::ShapeData,edges)+sizeof(data.edges[0])*data.count);
    dc->Unmap(p.params.Get(),0);
    p.nextOffset=0;
    dc->CSSetConstantBuffers(0,1,p.params.GetAddressOf());
    dc->CSSetShader(p.shader.Get(),nullptr,0);
    dc->CSSetUnorderedAccessViews(0,1,p.view.GetAddressOf(),nullptr);
    dc->Dispatch((data.width+7)/8,(data.height+7)/8,1);
    dc->ClearState();
}
int main(int argc,char**){
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&dc)));
    reference::preview::FigurePainter old;
    preview::FigurePainter now;
    assert(now.init(dev.Get(),1));
    if(argc>1)now.streaming=false;
    printf("constant buffer streaming: %s\n",now.streaming?"yes":"no");
    UINT wraps=0;
    size_t checked=0,extended=0;
    for(int n:{3,6,10,24,25,32,33,48,64,65,96,97,127,128,129,160,161,192,193,224,225,255,256}){
        double oldTime=0,newTime=0;
        size_t mismatch=0,total=0;
        for(UINT size:{9,32,57,62,63,64,65,72,83,88,127,203,251,255,256,257,511,512,513,1023,1024,375,492,768,1022}){
            bool large=size==375 || size==492 || size==768 || size==1022;
            if(large && !(n==96 || n==160 || n==192 || n==256))continue;
            UINT w=large?size:size>=255?64:size,h=large?size-1:size>=255?size:size-2;
            float color[]={0.071f,0.6512f,0.99f,0.871f};
            reference::preview::Outline a(w,h,color);
            preview::Outline b(w,h,color);
            auto point=[&](int i){
                double t=6.283185307179586*i/n+.17;
                float r=((n==10 || n==128) && (i&1))?.22f:.487f;
                return D2D1_POINT_2F{w*(.5f+r*float(cos(t))),h*(.5f+r*float(sin(t)))};
            };
            a.BeginFigure(point(0),D2D1_FIGURE_BEGIN_FILLED);b.BeginFigure(point(0),D2D1_FIGURE_BEGIN_FILLED);
            for(int i=1;i<n;i++){auto p=point(i);a.AddLines(&p,1);b.AddLines(&p,1);}
            a.EndFigure(D2D1_FIGURE_END_CLOSED);b.EndFigure(D2D1_FIGURE_END_CLOSED);
            auto before=now.nextOffset;
            if(!old.paint(dc.Get(),a.data)){
                assert(large && w*h*a.data.count>16u*1024*1024);
                allEdges(old,a.data);
                extended+=w*h;
            }
            if(!now.paint(dc.Get(),b.data)){
                assert(large && w>768);
                extended-=w*h;
                continue;
            }
            if(now.streaming){
                assert(now.nextOffset<=now.streamBytes && now.nextOffset%256==0);
                wraps+=now.nextOffset<before;
            }
            ComPtr<ID3D11Texture2D> stage;
            D3D11_TEXTURE2D_DESC d{2*w,h,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ};
            assert(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&stage)));
            D3D11_BOX box{0,0,0,w,h,1};
            dc->CopySubresourceRegion(stage.Get(),0,0,0,0,old.target.Get(),0,&box);
            dc->CopySubresourceRegion(stage.Get(),0,w,0,0,now.target.Get(),0,&box);
            D3D11_MAPPED_SUBRESOURCE m{};
            assert(SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)));
            for(UINT y=0;y<h;++y){
                auto p=reinterpret_cast<const UINT64*>(static_cast<BYTE*>(m.pData)+size_t(y)*m.RowPitch);
                for(UINT x=0;x<w;++x)if(p[x]!=p[w+x] && mismatch++==0)printf("first %d %d,%d %llx vs %llx\n",w,x,y,p[x],p[w+x]);
            }
            dc->Unmap(stage.Get(),0);
            total+=w*h;
            if(argc==1 && (size==72||size==251) && (n==3 || n==10 || n==25 || n==48 || n==96 || n==127 || n==128 || n==129 || n==256)){
                oldTime=0;newTime=0;
                for(int j=0;j<4;j++){
                    int loops=size==72?180:90;auto t0=measure(old,a.data,loops);
                    auto t1=measure(now,b.data,loops);
                    if(j){oldTime+=t0;newTime+=t1;}
                }
                printf("%u x %u: %.3f -> %.3f us; ",w,h,oldTime/3,newTime/3);
            }
        }
        printf("edges %d: mismatch %zu/%zu pixels\n",n,mismatch,total);
        fflush(stdout);
        assert(!mismatch);
        checked+=total;
    }
    assert(!now.streaming || wraps);
    printf("Within original limit: %zu pixels. Compared against all edges beyond limit: %zu pixels.\n",checked-extended,extended);
    printf("All %zu pixels matched, %u wraps observed in pixel checks.\n",checked,wraps);
}



