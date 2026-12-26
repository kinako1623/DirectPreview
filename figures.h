#pragma once
#include <d2d1.h>
#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cmath>
#include "visibility.h"
#include "textures.h"
#include "paint.h"
#include "paintBands.h"
#include "paintClip.h"
#include "paintBandsClip.h"

namespace preview {
struct ShapeData {
    float color[4];
    UINT width,height,count,pad;
    struct Edge { float x,y,endY,dxdy; } edges[256];
};
static_assert(sizeof(ShapeData)==4128);

struct Outline final : ID2D1SimplifiedGeometrySink {
    ShapeData data;
    D2D1_POINT_2F start{},last{};
    bool started=false,valid=true;
    Outline(UINT w,UINT h,const float* color){
        memcpy(data.color,color,sizeof data.color);
        data.width=w;data.height=h;data.count=data.pad=0;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
        if(!out)return E_POINTER;
        *out=nullptr;
        if(id!=__uuidof(IUnknown) && id!=__uuidof(ID2D1SimplifiedGeometrySink))return E_NOINTERFACE;
        *out=static_cast<ID2D1SimplifiedGeometrySink*>(this);return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return 2;}
    ULONG STDMETHODCALLTYPE Release() override {return 1;}
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p,D2D1_FIGURE_BEGIN begin) override {
        if(started || begin!=D2D1_FIGURE_BEGIN_FILLED)valid=false;
        started=true;last=start=p;
    }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points,UINT n) override {
        for(UINT i=0;i<n && valid;i++){
            const auto p=points[i];
            if(last.y!=p.y){
                const float slope=(p.x-last.x)/(p.y-last.y);
                if(data.count==256 || !std::isfinite(slope)){valid=false;return;}
                data.edges[data.count++]={last.x,last.y,p.y,slope};
            }
            last=p;
        }
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT*,UINT) override {valid=false;}
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override {AddLines(&start,1);}
    HRESULT STDMETHODCALLTYPE Close() override {return valid && data.count>=2?S_OK:E_FAIL;}
};

// Every call overwrites the entire output rectangle. No pixels are reused.
struct FigurePainter {
    static constexpr UINT side=1024;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> immediate;
    Microsoft::WRL::ComPtr<ID3D11Buffer> params;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> view;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader,bandShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> clipShader,clipBandShader;
    UINT capacity{};
    static constexpr UINT streamBytes=65536;
    bool streaming{};
    UINT nextOffset{};
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
    UINT budgetSamples{};
    bool highMemory{};
    // Newly eligible large textures can exhaust the host's pool when their
    // dimensions keep changing. Revert to its old path for this playback.
    bool largeTextureAllowed(){
        if(!highMemory && adapter && (budgetSamples++&127)==0){
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if(SUCCEEDED(adapter->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)) && info.Budget)
                highMemory=info.CurrentUsage>=info.Budget*3/4;
        }
        return !highMemory;
    }
    bool init(ID3D11Device* dev, UINT extent){
        if(device.Get()!=dev){
            *this={};
            D3D11_BUFFER_DESC cb{sizeof(ShapeData)+128*2*sizeof(UINT)+sizeof(Crop),D3D11_USAGE_DYNAMIC,D3D11_BIND_CONSTANT_BUFFER,D3D11_CPU_ACCESS_WRITE};
            D3D11_FEATURE_DATA_D3D11_OPTIONS opts{};
            streaming=SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS,&opts,sizeof opts)) &&
                opts.ConstantBufferOffsetting && opts.MapNoOverwriteOnDynamicConstantBuffer;
            if(streaming)cb.ByteWidth=streamBytes;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> dc;
            dev->GetImmediateContext(&dc);
            if(FAILED(dc.As(&immediate)) ||
               FAILED(dev->CreateComputeShader(paintCode,sizeof paintCode,nullptr,&shader)) ||
               FAILED(dev->CreateComputeShader(bandCode,sizeof bandCode,nullptr,&bandShader)) ||
               FAILED(dev->CreateComputeShader(clipCode,sizeof clipCode,nullptr,&clipShader)) ||
               FAILED(dev->CreateComputeShader(clipBandCode,sizeof clipBandCode,nullptr,&clipBandShader)) ||
               FAILED(dev->CreateBuffer(&cb,nullptr,&params)))return false;
            device=dev;
            Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
            Microsoft::WRL::ComPtr<IDXGIAdapter> gpu;
            if(SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&gpu)))gpu.As(&adapter);
        }
        if(extent<=capacity)return true;
        UINT size=128;
        while(size<extent)size*=2;
        D3D11_TEXTURE2D_DESC tex{size,size,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> next;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> nextView;
        if(FAILED(dev->CreateTexture2D(&tex,nullptr,&next)) ||
           FAILED(dev->CreateUnorderedAccessView(next.Get(),nullptr,&nextView)))return false;
        target=std::move(next);view=std::move(nextView);capacity=size;
        return true;
    }
    bool paint(ID3D11DeviceContext* context,const ShapeData& data){
        return paint(context,data,[]()->ID3D11Texture2D*{return nullptr;});
    }
    template<class Allocate>
    bool paint(ID3D11DeviceContext* context,const ShapeData& data,Allocate allocate,const Crop* crop=nullptr){
        if(!data.width || !data.height || data.width>side || data.height>side || data.count<2 || data.count>256)return false;
        if(crop && (crop->left>=crop->right || crop->top>=crop->bottom ||
                    crop->right>data.width || crop->bottom>data.height))return false;
        const UINT width=crop?crop->right-crop->left:data.width;
        const UINT height=crop?crop->bottom-crop->top:data.height;
        const bool useBands=data.count>24;
        const UINT shift=data.height<=256?1:data.height<=512?2:3;
        const UINT bands=useBands?((data.height-1)>>shift)+1:0;
        UINT masks[256];
        bool tiles=useBands && data.width>=160;
        struct Sides { float lo[2],hi[2]; } extents[128];
        if(tiles)for(UINT i=0;i<bands;++i)extents[i]={{1024,1024},{0,0}};
        const auto& finalEdge=data.edges[data.count-1];
        bool sign=finalEdge.y<finalEdge.endY;
        UINT turns=0;
        float ymin=float(data.height),ymax=0;
        UINT visits=data.count*data.height;
        if(useBands){
            // One mask per 2, 4 or 8 rows, with up to 32 consecutive blocks of edges.
            visits=0;
            memset(masks,0,bands*sizeof(UINT));
            const UINT step=(data.count+31)/32;
            UINT bit=1;
            for(UINT i=0;i<data.count;i+=step,bit<<=1){
                float lo=float(data.height),hi=0;
                const UINT stop=std::min(i+step,data.count);
                float left=float(data.width),right=0;
                bool reverse=false;
                for(UINT j=i;j<stop;++j){
                    const auto& e=data.edges[j];
                    lo=std::min(lo,std::min(e.y,e.endY));
                    hi=std::max(hi,std::max(e.y,e.endY));
                    if(tiles){
                        const float x1=e.x+(e.endY-e.y)*e.dxdy;
                        left=std::min(left,std::min(e.x,x1));
                        right=std::max(right,std::max(e.x,x1));
                        const bool up=e.y<e.endY;
                        if(up!=sign){++turns;reverse|=i!=j;sign=up;}
                    }
                }
                const UINT begin=UINT(std::max(lo,0.f))>>shift;
                const UINT end=std::min((UINT(std::min(hi,float(data.height)))>>shift)+1,bands);
                for(UINT b=begin;b<end;++b)masks[b]|=bit;
                if(tiles){
                    ymin=std::min(ymin,lo);
                    ymax=std::max(ymax,hi);
                    if(turns>2 || !(left>=-1024 && right<=2048))tiles=false;
                    for(UINT b=begin;b<end;++b){
                        auto& r=extents[b];
                        if(reverse)r={{0,0},{1024,1024}};
                        else{
                            r.lo[sign]=std::min(r.lo[sign],left);
                            r.hi[sign]=std::max(r.hi[sign],right);
                        }
                    }
                }
                // The shader visits each edge in this block for just these rows.
                visits+=(stop-i)*(std::min(end<<shift,data.height)-(begin<<shift));
            }
        }
        constexpr UINT budget=16u*1024*1024;
        if(visits*data.width>budget)return false;
        Microsoft::WRL::ComPtr<ID3D11Device> owner;
        context->GetDevice(&owner);
        if(!init(owner.Get(),std::max(data.width,data.height)) || context->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
        if(data.count*data.width*data.height>budget && !largeTextureAllowed())return false;
        const UINT bytes=UINT(offsetof(ShapeData,edges)+data.count*sizeof(ShapeData::Edge));
        tiles=tiles && turns==2;
        if(tiles){
            for(UINT b=0;b<bands;++b){
                auto& s=extents[b];
                UINT packed=0;
                if(b && (b<<shift)>=ymin && ((b+1)<<shift)<=ymax && s.lo[0]<=s.hi[0] && s.lo[1]<=s.hi[1]){
                    UINT dir=s.lo[0]<s.lo[1]?0:1;
                    auto low=[](float x){return UINT(std::clamp(x-1.f,0.f,1024.f))/8;};
                    auto high=[](float x){return UINT(std::clamp(x+1.f,0.f,1024.f))/8+1;};
                    packed=low(s.lo[dir])|(high(s.hi[dir])<<8)|(low(s.lo[1-dir])<<16)|
                        (high(std::max(s.hi[0],s.hi[1]))<<24);
                }
                masks[bands+b]=packed;
            }
        }
        const UINT entries=tiles?2*bands:bands;
        const UINT clipAt=(bytes+entries*4+15)&~15u;
        const UINT aligned=(clipAt+(crop?UINT(sizeof(Crop)):0)+255)&~255u;
        const UINT offset=streaming && nextOffset+aligned<=streamBytes ? nextOffset : 0;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(context->Map(params.Get(),0,offset?D3D11_MAP_WRITE_NO_OVERWRITE:D3D11_MAP_WRITE_DISCARD,0,&m)))return false;
        auto dst=static_cast<BYTE*>(m.pData)+offset;
        memcpy(dst,&data,bytes);
        const UINT limits=(tiles?bands:0)|(crop?((clipAt/16-2)<<16):0);
        memcpy(dst+offsetof(ShapeData,pad),&limits,sizeof limits);
        if(useBands)memcpy(dst+bytes,masks,entries*sizeof(UINT));
        if(crop)memcpy(dst+clipAt,crop,sizeof(*crop));
        context->Unmap(params.Get(),0);
        nextOffset=offset+aligned;
        ID3D11Texture2D* output=allocate();
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> outputView;
        if(output)views.get(output,outputView.GetAddressOf(),[&](auto out){owner->CreateUnorderedAccessView(output,nullptr,out);});
        ID3D11UnorderedAccessView* destination=outputView?outputView.Get():view.Get();
        if(crop){
            const float clear[4]{};
            context->ClearUnorderedAccessViewFloat(destination,clear);
        }
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> oldShader;
        Microsoft::WRL::ComPtr<ID3D11Buffer> oldBuffer;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> oldView;
        ID3D11ClassInstance* classes[D3D11_SHADER_MAX_INTERFACES];
        UINT n=D3D11_SHADER_MAX_INTERFACES,first=0,count=0;
        context->CSGetShader(&oldShader,classes,&n);
        immediate->CSGetConstantBuffers1(0,1,&oldBuffer,&first,&count);
        context->CSGetUnorderedAccessViews(0,1,&oldView);
        auto program=crop?(useBands?clipBandShader.Get():clipShader.Get()):(useBands?bandShader.Get():shader.Get());
        context->CSSetShader(program,nullptr,0);
        if(streaming){
            const UINT from=offset/16,length=aligned/16;
            immediate->CSSetConstantBuffers1(0,1,params.GetAddressOf(),&from,&length);
        }else context->CSSetConstantBuffers(0,1,params.GetAddressOf());
        context->CSSetUnorderedAccessViews(0,1,&destination,nullptr);
        if(useBands)context->Dispatch((width+31)/32,(height+1)/2,1);
        else context->Dispatch((width+7)/8,(height+7)/8,1);
        context->CSSetUnorderedAccessViews(0,1,oldView.GetAddressOf(),nullptr);
        if(oldBuffer)immediate->CSSetConstantBuffers1(0,1,oldBuffer.GetAddressOf(),&first,&count);
        else context->CSSetConstantBuffers(0,1,oldBuffer.GetAddressOf());
        context->CSSetShader(oldShader.Get(),n?classes:nullptr,n);
        for(UINT i=0;i<n;++i)if(classes[i])classes[i]->Release();
        if(output && !outputView){
            D3D11_BOX box{0,0,0,data.width,data.height,1};
            context->CopySubresourceRegion(output,0,0,0,0,target.Get(),0,&box);
        }
        return true;
    }
};
}





