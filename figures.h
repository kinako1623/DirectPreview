#pragma once
#include <d2d1.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cmath>
#include "paint.h"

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

// Only the command resources survive the call. Every pixel in the output rectangle is overwritten.
struct FigurePainter {
    static constexpr UINT side=1024;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deferred;
    Microsoft::WRL::ComPtr<ID3D11Buffer> params;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> view;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    bool init(ID3D11Device* dev){
        if(device.Get()==dev)return true;
        *this={};
        D3D11_BUFFER_DESC cb{sizeof(ShapeData),D3D11_USAGE_DYNAMIC,D3D11_BIND_CONSTANT_BUFFER,D3D11_CPU_ACCESS_WRITE};
        D3D11_TEXTURE2D_DESC tex{side,side,1,1,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS};
        if(FAILED(dev->CreateComputeShader(paintCode,sizeof paintCode,nullptr,&shader)) ||
           FAILED(dev->CreateDeferredContext(0,&deferred)) || FAILED(dev->CreateBuffer(&cb,nullptr,&params)) ||
           FAILED(dev->CreateTexture2D(&tex,nullptr,&target)) ||
           FAILED(dev->CreateUnorderedAccessView(target.Get(),nullptr,&view)))return false;
        device=dev;
        return true;
    }
    bool paint(ID3D11DeviceContext* context,const ShapeData& data){
        if(!data.width || !data.height || data.width>side || data.height>side || data.count<2 || data.count>256 ||
           size_t(data.width)*data.height*data.count>16u*1024*1024)return false;
        Microsoft::WRL::ComPtr<ID3D11Device> dev;
        context->GetDevice(&dev);
        if(!init(dev.Get()))return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(deferred->Map(params.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&m)))return false;
        memcpy(m.pData,&data,offsetof(ShapeData,edges)+data.count*sizeof(ShapeData::Edge));
        deferred->Unmap(params.Get(),0);
        deferred->CSSetShader(shader.Get(),nullptr,0);
        deferred->CSSetConstantBuffers(0,1,params.GetAddressOf());
        deferred->CSSetUnorderedAccessViews(0,1,view.GetAddressOf(),nullptr);
        deferred->Dispatch((data.width+7)/8,(data.height+7)/8,1);
        Microsoft::WRL::ComPtr<ID3D11CommandList> list;
        if(FAILED(deferred->FinishCommandList(FALSE,&list))){*this={};return false;}
        context->ExecuteCommandList(list.Get(),TRUE);
        return true;
    }
};
}
