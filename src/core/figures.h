#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include "curves.h"
#include "host_state.h"
#include "textures.h"
#include "fullEdge.h"
#include "fullArea.h"
#include "emptyEdge.h"
#include "emptyArea.h"
#include "curveBand.h"
#include "cornerBand.h"
#include "bandArea.h"
#include "figureAll.h"
#include "allArea.h"

namespace preview {
// The corners of a line that cannot follow its curves: straight pieces between two sides with mitered corners.
struct Corners {
    static constexpr UINT most=256;
    D2D1_POINT_2F points[most+1],one[most+1],two[most+1]; // the first one comes again at the end
    UINT count=0;
    // False if there are too many points, where a side folds back on itself, or where Direct2D
    // would cut the corner off.
    bool find(const Curve* curves,size_t n,float half){
        // Where curves meet, a corner goes by their own directions and not by those of the straight pieces. 0,0 elsewhere.
        D2D1_POINT_2F along[most],before[most+1],after[most+1];
        const auto way=[](D2D1_POINT_2F a,D2D1_POINT_2F b){
            const float x=b.x-a.x,y=b.y-a.y,l=x*x+y*y;
            const float k=l>0?1/std::sqrt(l):0;
            return D2D1_POINT_2F{x*k,y*k};
        };
        const auto put=[&](D2D1_POINT_2F p){points[count]=p;before[count]=after[count]={};count++;};
        count=0;
        put(curves->points[0]);
        for(size_t i=0;i<n;i++){
            const auto p=curves[i].points;
            const float parts=std::sqrt(std::sqrt(2304*bendSquared(p))); // the piece at a corner reaches out further than its curve, so half as long
            if(!(parts<most))return false;
            const int cuts=std::max(1,int(std::ceil(parts)));
            D2D1_POINT_2F to[most+cutRoom];
            if(cuts==1)to[0]=p[3];
            else cut(p,cuts,to);
            const UINT start=count-1;
            for(int j=0;j<cuts;j++)if(!same(to[j],points[count-1])){
                if(count>most)return false;
                put(to[j]);
            }
            if(count-1==start)continue;
            after[start]=way(p[0],p[1]);
            before[count-1]=way(p[2],p[3]);
        }
        if(count<4 || !same(points[0],points[count-1]))return false;
        before[0]=before[--count];
        points[count]=points[0];
        for(UINT i=0;i<count;i++)along[i]=way(points[i],points[i+1]);
        const auto either=[](D2D1_POINT_2F a,D2D1_POINT_2F b){return a.x!=0 || a.y!=0?a:b;};
        for(UINT i=0;i<count;i++){
            const auto a=either(before[i],along[(i?i:count)-1]),b=either(after[i],along[i]);
            const float k=1+a.x*b.x+a.y*b.y; // 2/k is the square of the miter's length
            if(k<0.02f)return false;
            const float f=half/k,x=-(a.y+b.y)*f,y=(a.x+b.x)*f;
            one[i]={points[i].x+x,points[i].y+y};
            two[i]={points[i].x-x,points[i].y-y};
        }
        one[count]=one[0];two[count]=two[0];
        // Where a side goes back, its pieces lie on each other, and what they cover is added up.
        for(UINT i=0;i<count;i++)for(const auto side:{one,two})
            if((side[i+1].x-side[i].x)*along[i].x+(side[i+1].y-side[i].y)*along[i].y<-1e-3f)return false;
        return true;
    }
private:
    static bool same(D2D1_POINT_2F a,D2D1_POINT_2F b){return std::abs(a.x-b.x)+std::abs(a.y-b.y)<=1e-3f;}
};

// Draws one closed figure or a line along it over the whole of a texture. Only the pixels near the outline take work: a line
// is drawn over an empty texture, and from a texture full of the color goes what is outside. All of it does if the figure is
// opaque, else the rounding to 16 bits can leave up to .0006 there.
struct FigurePainter {
    template<class T>using Ptr=Microsoft::WRL::ComPtr<T>;
    // What the shaders know of a figure, before its curves. See figures.hlsl.
    struct Head { float how[4],color[4]; UINT quads; float scale[2],ground; };
    static constexpr UINT few=2048,most=65536; // bytes of constants, for nearly every figure and for the largest

    Ptr<ID3D11Device> device;
    ID3D11DeviceContext* context{};
    // The ways to draw, by the numbers of their shaders: into a full or an empty texture, a line along curves or with corners.
    enum Way { full,empty,curved,cornered };
    Ptr<ID3D11VertexShader> vs[4],allVs;
    Ptr<ID3D11PixelShader> ps[4],allPs;
    Ptr<ID3D11BlendState> add;
    Ptr<ID3D11RasterizerState> raster;
    Ptr<ID3D11Buffer> constants[2];
    Row<Curve> pieces;

    bool init(ID3D11DeviceContext* dc){
        if(dc==context)return true;
        *this={};
        Ptr<ID3D11Device> dev;
        dc->GetDevice(&dev);
        D3D11_BLEND_DESC b{};
        b.RenderTarget[0]={TRUE,D3D11_BLEND_ONE,D3D11_BLEND_ONE,D3D11_BLEND_OP_ADD,D3D11_BLEND_ONE,D3D11_BLEND_ONE,D3D11_BLEND_OP_ADD,D3D11_COLOR_WRITE_ENABLE_ALL};
        D3D11_RASTERIZER_DESC r{D3D11_FILL_SOLID,D3D11_CULL_NONE};
        r.DepthClipEnable=TRUE;
        D3D11_BUFFER_DESC buffer{few,D3D11_USAGE_DYNAMIC,D3D11_BIND_CONSTANT_BUFFER,D3D11_CPU_ACCESS_WRITE},larger=buffer;
        larger.ByteWidth=most;
        if(FAILED(dev->CreateVertexShader(fullEdgeCode,sizeof fullEdgeCode,nullptr,&vs[full])) ||
           FAILED(dev->CreatePixelShader(fullAreaCode,sizeof fullAreaCode,nullptr,&ps[full])) ||
           FAILED(dev->CreateVertexShader(emptyEdgeCode,sizeof emptyEdgeCode,nullptr,&vs[empty])) ||
           FAILED(dev->CreatePixelShader(emptyAreaCode,sizeof emptyAreaCode,nullptr,&ps[empty])) ||
           FAILED(dev->CreateVertexShader(curveBandCode,sizeof curveBandCode,nullptr,&vs[curved])) ||
           FAILED(dev->CreateVertexShader(cornerBandCode,sizeof cornerBandCode,nullptr,&vs[cornered])) ||
           FAILED(dev->CreatePixelShader(bandAreaCode,sizeof bandAreaCode,nullptr,&ps[curved])) ||
           FAILED(dev->CreateVertexShader(figureAllCode,sizeof figureAllCode,nullptr,&allVs)) ||
           FAILED(dev->CreatePixelShader(allAreaCode,sizeof allAreaCode,nullptr,&allPs)) ||
           FAILED(dev->CreateBlendState(&b,&add)) || FAILED(dev->CreateRasterizerState(&r,&raster)) ||
           FAILED(dev->CreateBuffer(&buffer,nullptr,&constants[0])) || FAILED(dev->CreateBuffer(&larger,nullptr,&constants[1])))return false;
        ps[cornered]=ps[curved];
        device=dev;context=dc; // which lasts as long as the device
        return true;
    }
    // half: how far a line reaches to each side of the outline, or 0 to fill the figure. The curves go round once. False means
    // the caller has to draw it. Then it was not asked for a texture, or gave none, or one that cannot be drawn to.
    template<class Allocate>bool paint(ID3D11DeviceContext* dc,const Curve* curves,size_t n,float half,UINT w,UINT h,const float* color,Allocate allocate){
        if(!n || n>1024 || !init(dc))return false;
        const float alpha=color[3],none[4]{};
        Head head{{0,0,float(w),float(h)},{color[0]*alpha,color[1]*alpha,color[2]*alpha,alpha},0,{2.f/w,-2.f/h}};
        pieces.clear();
        Way way=curved;
        float bent=0; // the most that a piece bends, squared
        if(half>0){
            if(smooth(curves,n,half)){
                head.how[0]=half;
                for(size_t i=0;i<n;i++)bent=std::max(bent,4*bendSquared(curves[i].points)); // the outer side bends up to twice as far
                memcpy(pieces.add(n),curves,n*sizeof(Curve));
            }
            else{
                Corners c;
                if(!c.find(curves,n,half))return false;
                way=cornered;
                const auto to=pieces.add(c.count);
                for(UINT i=0;i<c.count;i++)to[i]={{c.one[i],c.one[i+1],c.two[i+1],c.two[i]}};
            }
        }
        else way=fill(curves,n,float(w),float(h),head.how,bent)?full:empty;
        // How many straight edges stay within 1/16 pixel of a curve. The shader works out how many of them each one takes.
        const float edges=std::sqrt(std::sqrt(144*bent));
        if(!(edges<255))return false;
        head.quads=edges<.99f?1:UINT(edges+1.01f);
        head.ground=way==full;
        const size_t bytes=pieces.size()*sizeof(Curve);
        const auto feed=constants[sizeof head+bytes>few].Get();
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(dc->Map(feed,0,D3D11_MAP_WRITE_DISCARD,0,&m)))return false;
        memcpy(m.pData,&head,sizeof head);
        memcpy(static_cast<BYTE*>(m.pData)+sizeof head,pieces.data(),bytes);
        dc->Unmap(feed,0);
        ID3D11Texture2D* const texture=allocate();
        Ptr<ID3D11RenderTargetView> target;
        if(texture)views.get(texture,target.GetAddressOf(),[&](auto out){device->CreateRenderTargetView(texture,nullptr,out);});
        if(!target)return false;
        const HostState host(dc,false);
        const D3D11_VIEWPORT all{0,0,float(w),float(h),0,1};
        const bool little=size_t(w)*h<=smallest;
        if(!little)dc->ClearRenderTargetView(target.Get(),way==full?head.color:none);
        dc->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);
        dc->RSSetState(raster.Get());
        dc->RSSetViewports(1,&all);
        dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        dc->VSSetConstantBuffers(13,1,&feed);
        if(little){
            // To draw on what was just cleared, the GPU waits longer than it takes to fill a small texture.
            dc->OMSetBlendState(nullptr,nullptr,~0u);
            dc->VSSetShader(allVs.Get(),nullptr,0);
            dc->PSSetShader(allPs.Get(),nullptr,0);
            dc->Draw(3,0);
        }
        dc->OMSetBlendState(add.Get(),nullptr,~0u);
        dc->VSSetShader(vs[way].Get(),nullptr,0);
        dc->PSSetShader(ps[way].Get(),nullptr,0);
        dc->DrawInstanced(4,head.quads*UINT(pieces.size()),0,0);
        return true;
    }
    static constexpr size_t smallest=128*128; // pixels
    // Whether the shader can put both sides of a line along the curves: no corners, and no bend that is tighter than the line.
    static bool smooth(const Curve* curves,size_t n,float half){
        const auto way=[](D2D1_POINT_2F a,D2D1_POINT_2F b){return D2D1_POINT_2F{b.x-a.x,b.y-a.y};};
        const auto cross=[](D2D1_POINT_2F a,D2D1_POINT_2F b){return a.x*b.y-a.y*b.x;};
        const auto dot=[](D2D1_POINT_2F a,D2D1_POINT_2F b){return a.x*b.x+a.y*b.y;};
        const auto between=[](D2D1_POINT_2F a,D2D1_POINT_2F b,float t){return D2D1_POINT_2F{a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t};};
        auto before=way(curves[n-1].points[2],curves[n-1].points[3]);
        for(size_t i=0;i<n;i++){
            const auto p=curves[i].points;
            const auto a=way(p[0],p[1]),b=way(p[1],p[2]),c=way(p[2],p[3]);
            const float turn=cross(before,a),along=dot(before,a);
            if(!(along>0 && std::abs(turn)<=1e-3f*along))return false;
            // An arc bends most at its ends and its middle if it is one of an oval, and near .2 and .8 if it is one of a circle.
            bool close=false;
            for(const float t:{0.f,.5f,1.f,.2f,.8f}){
                if(t==.2f && !close)break; // the difference is under a hundredth
                const auto ab=between(a,b,t),bc=between(b,c,t),first=between(ab,bc,t);
                const float l=dot(first,first),bends=cross(first,way(ab,bc))*half*2/3; // over |first|^3 it is the curvature times half
                if(!(bends*bends<=l*l*l))return false;
                close|=bends*bends>.9f*l*l*l;
            }
            before=c;
        }
        return true;
    }
private:
    // True if the figure has just a left and a right side, and the pieces are about what is outside of it.
    bool fill(const Curve* curves,size_t n,float w,float h,float* how,float& bent){
        // Cut where a curve turns up or down, so that each piece belongs to one side.
        Curve all[64];
        size_t count=0;
        float area=0,top=curves->points[0].y,bottom=top,left=curves->points[0].x,right=left;
        int turns=0,first=0,last=0;
        const auto take=[&](const Curve& c){
            const auto p=c.points;
            if(count<std::size(all))all[count]=c;
            count++;
            for(int k=0;k<3;k++)area+=p[k].x*p[k+1].y-p[k+1].x*p[k].y;
            top=std::min(top,p[3].y);bottom=std::max(bottom,p[3].y);
            for(int k=1;k<4;k++){left=std::min(left,p[k].x);right=std::max(right,p[k].x);}
            bent=std::max(bent,bendSquared(p));
            const int way=p[3].y>p[0].y?1:p[3].y<p[0].y?-1:0;
            if(!way)return;
            if(!first)first=way;
            else turns+=way!=last;
            last=way;
        };
        for(size_t i=0;i<n;i++){
            auto c=curves[i];
            for(int k=0;k<3;k++){
                const auto p=c.points;
                const float a=p[1].y-p[0].y,b=p[2].y-p[1].y,d=p[3].y-p[2].y;
                if((a>=0 && b>=0 && d>=0) || (a<=0 && b<=0 && d<=0) || k==2)break;
                // The first of the turns, which are where a(1-t)^2+2bt(1-t)+dt^2 is 0.
                const float s=a-2*b+d,q=b*b-a*d;
                if(q<=0)break;
                const float root=std::sqrt(q),e=a-b+(a<b?-root:root); // both roots are e/s and a/e
                float t=2;
                for(const float r:{e/s,a/e})if(r>1e-4f && r<.9999f)t=std::min(t,r);
                if(t>1)break;
                const auto between=[&](D2D1_POINT_2F x,D2D1_POINT_2F y){return D2D1_POINT_2F{x.x+(y.x-x.x)*t,x.y+(y.y-x.y)*t};};
                const auto ab=between(p[0],p[1]),bc=between(p[1],p[2]),cd=between(p[2],p[3]),abc=between(ab,bc),bcd=between(bc,cd),on=between(abc,bcd);
                take({{p[0],ab,abc,on}});
                c={{on,bcd,cd,p[3]}};
            }
            take(c);
        }
        turns+=first!=last;
        const bool two=turns==2 && count<=std::size(all);
        const float way=area>0?1.f:-1.f; // clockwise, so that the right side goes down
        if(!two){
            // A pixel column through the middle of what is seen. An edge fills only what is between itself and that column.
            // As the figure is closed, the rest cancels out.
            how[0]=std::floor((std::clamp(left,0.f,w)+std::clamp(right,0.f,w))/2);
            how[1]=-way;
            for(size_t i=0;i<n;i++)bent=std::max(bent,bendSquared(curves[i].points)); // as they were, which can take more edges than their parts
            memcpy(pieces.add(n),curves,n*sizeof(Curve));
            return false;
        }
        how[1]=way;
        memcpy(pieces.add(count),all,count*sizeof(Curve));
        // Above and below it everything is outside: to the left of an edge at the end of the texture.
        const auto level=[&](float from,float to){*pieces.add(1)=way>0?Curve::line({w,to},{w,from}):Curve::line({w,from},{w,to});};
        if(top>0)level(0,top);
        if(bottom<h)level(bottom,h);
        return true;
    }
};
}
