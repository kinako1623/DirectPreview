#pragma once
#include <d2d1.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <cmath>
#include "paint.h"
#include "paintBands.h"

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
    UINT capacity{};
    static constexpr UINT streamBytes=65536;
    bool streaming{};
    UINT nextOffset{};
    bool init(ID3D11Device* dev, UINT extent){
        if(device.Get()!=dev){
            *this={};
            D3D11_BUFFER_DESC cb{sizeof(ShapeData)+128*sizeof(UINT),D3D11_USAGE_DYNAMIC,D3D11_BIND_CONSTANT_BUFFER,D3D11_CPU_ACCESS_WRITE};
            D3D11_FEATURE_DATA_D3D11_OPTIONS opts{};
            streaming=SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS,&opts,sizeof opts)) &&
                opts.ConstantBufferOffsetting && opts.MapNoOverwriteOnDynamicConstantBuffer;
            if(streaming)cb.ByteWidth=streamBytes;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> dc;
            dev->GetImmediateContext(&dc);
            if(FAILED(dc.As(&immediate)) ||
               FAILED(dev->CreateComputeShader(paintCode,sizeof paintCode,nullptr,&shader)) ||
               FAILED(dev->CreateComputeShader(bandCode,sizeof bandCode,nullptr,&bandShader)) ||
               FAILED(dev->CreateBuffer(&cb,nullptr,&params)))return false;
            device=dev;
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
        if(!data.width || !data.height || data.width>side || data.height>side || data.count<2 || data.count>256 ||
           size_t(data.width)*data.height*data.count>16u*1024*1024)return false;
        Microsoft::WRL::ComPtr<ID3D11Device> dev;
        context->GetDevice(&dev);
        if(!init(dev.Get(),std::max(data.width,data.height)) || context->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
        const bool useBands=data.count>24;
        const UINT shift=data.height<=256?1:data.height<=512?2:3;
        const UINT bands=useBands?((data.height-1)>>shift)+1:0;
        const UINT bytes=UINT(offsetof(ShapeData,edges)+data.count*sizeof(ShapeData::Edge));
        const UINT aligned=(bytes+bands*4+255)&~255u;
        const UINT offset=streaming && nextOffset+aligned<=streamBytes ? nextOffset : 0;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(context->Map(params.Get(),0,offset?D3D11_MAP_WRITE_NO_OVERWRITE:D3D11_MAP_WRITE_DISCARD,0,&m)))return false;
        auto dst=static_cast<BYTE*>(m.pData)+offset;
        memcpy(dst,&data,bytes);
        if(useBands){
            // One mask per 2, 4 or 8 rows, with up to 32 consecutive blocks of edges.
            UINT masks[128];
            memset(masks,0,bands*sizeof(UINT));
            const UINT step=(data.count+31)/32;
            UINT bit=1;
            for(UINT i=0;i<data.count;i+=step,bit<<=1){
                float lo=float(data.height),hi=0;
                for(UINT j=i;j<std::min(i+step,data.count);++j){
                    const auto& e=data.edges[j];
                    lo=std::min(lo,std::min(e.y,e.endY));
                    hi=std::max(hi,std::max(e.y,e.endY));
                }
                const UINT begin=UINT(std::max(lo,0.f))>>shift;
                const UINT end=std::min((UINT(std::min(hi,float(data.height)))>>shift)+1,bands);
                for(UINT b=begin;b<end;++b)masks[b]|=bit;
            }
            memcpy(dst+bytes,masks,bands*sizeof(UINT));
        }
        context->Unmap(params.Get(),0);
        nextOffset=offset+aligned;
        // The private resources cannot alias host inputs. Restore the three bindings we change.
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> oldShader;
        Microsoft::WRL::ComPtr<ID3D11Buffer> oldBuffer;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> oldView;
        ID3D11ClassInstance* classes[D3D11_SHADER_MAX_INTERFACES];
        UINT n=D3D11_SHADER_MAX_INTERFACES,first=0,count=0;
        context->CSGetShader(&oldShader,classes,&n);
        immediate->CSGetConstantBuffers1(0,1,&oldBuffer,&first,&count);
        context->CSGetUnorderedAccessViews(0,1,&oldView);
        context->CSSetShader(useBands?bandShader.Get():shader.Get(),nullptr,0);
        if(streaming){
            const UINT from=offset/16,length=aligned/16;
            immediate->CSSetConstantBuffers1(0,1,params.GetAddressOf(),&from,&length);
        }else context->CSSetConstantBuffers(0,1,params.GetAddressOf());
        context->CSSetUnorderedAccessViews(0,1,view.GetAddressOf(),nullptr);
        if(useBands)context->Dispatch((data.width+31)/32,(data.height+1)/2,1);
        else context->Dispatch((data.width+7)/8,(data.height+7)/8,1);
        context->CSSetUnorderedAccessViews(0,1,oldView.GetAddressOf(),nullptr);
        if(oldBuffer)immediate->CSSetConstantBuffers1(0,1,oldBuffer.GetAddressOf(),&first,&count);
        else context->CSSetConstantBuffers(0,1,oldBuffer.GetAddressOf());
        context->CSSetShader(oldShader.Get(),n?classes:nullptr,n);
        for(UINT i=0;i<n;++i)if(classes[i])classes[i]->Release();
        return true;
    }
};
}





