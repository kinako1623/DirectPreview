#pragma once
#include <d2d1_1.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <vector>
#include "textures.h"
#include "fillEdge.h"
#include "fillArea.h"
#include "strokeEdge.h"
#include "strokeArea.h"
#include "glyph.h"
#include "glyphColor.h"

namespace preview {
// Stands in for the path geometry the host fills with one glyph outline from DirectWrite and draws at once.
// Keeps the points as they come, so Direct2D neither stores the outline nor has to stream it back.
struct GlyphOutline final : ID2D1PathGeometry {
    enum class Step : BYTE { begin,line,curve,end };
    struct Sink final : ID2D1GeometrySink {
        std::vector<Step> steps;
        std::vector<D2D1_POINT_2F> points;
        D2D1_FILL_MODE mode{};
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** v) override {
            if(!v)return E_POINTER;
            *v=nullptr;
            if(id!=__uuidof(IUnknown) && id!=__uuidof(ID2D1SimplifiedGeometrySink) && id!=__uuidof(ID2D1GeometrySink))return E_NOINTERFACE;
            *v=static_cast<ID2D1GeometrySink*>(this);return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override {return 2;}
        ULONG STDMETHODCALLTYPE Release() override {return 1;}
        void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE m) override {mode=m;}
        void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p,D2D1_FIGURE_BEGIN) override {steps.push_back(Step::begin);points.push_back(p);}
        void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* p,UINT32 n) override {
            steps.insert(steps.end(),n,Step::line);points.insert(points.end(),p,p+n);
        }
        void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* b,UINT32 n) override {
            steps.insert(steps.end(),n,Step::curve);points.insert(points.end(),&b->point1,&b->point1+n*3);
        }
        void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override {steps.push_back(Step::end);}
        void STDMETHODCALLTYPE AddLine(D2D1_POINT_2F p) override {AddLines(&p,1);}
        void STDMETHODCALLTYPE AddBezier(const D2D1_BEZIER_SEGMENT* b) override {AddBeziers(b,1);}
        HRESULT STDMETHODCALLTYPE Close() override {return S_OK;}
        // DirectWrite gives filled, closed figures of lines and cubic curves, never these.
        void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
        void STDMETHODCALLTYPE AddQuadraticBezier(const D2D1_QUADRATIC_BEZIER_SEGMENT*) override {}
        void STDMETHODCALLTYPE AddQuadraticBeziers(const D2D1_QUADRATIC_BEZIER_SEGMENT*,UINT32) override {}
        void STDMETHODCALLTYPE AddArc(const D2D1_ARC_SEGMENT*) override {}
    } sink;
    template<class To>void replay(To& to) const {
        auto p=sink.points.data();
        for(auto step:sink.steps)switch(step){
            case Step::begin: to.BeginFigure(*p++,D2D1_FIGURE_BEGIN_FILLED);break;
            case Step::line: to.AddLine(*p++);break;
            case Step::curve: {const D2D1_BEZIER_SEGMENT b{p[0],p[1],p[2]};to.AddBezier(&b);p+=3;break;}
            case Step::end: to.EndFigure(D2D1_FIGURE_END_CLOSED);
        }
    }
    // For the outlines Direct2D has to draw after all.
    bool copyTo(ID2D1PathGeometry* path) const {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> to;
        if(FAILED(path->Open(&to)))return false;
        to->SetFillMode(sink.mode);
        replay(*to.Get());
        return SUCCEEDED(to->Close());
    }
    HRESULT STDMETHODCALLTYPE Open(ID2D1GeometrySink** v) override {sink.steps.clear();sink.points.clear();*v=&sink;return S_OK;}
    ULONG STDMETHODCALLTYPE AddRef() override {return 2;}
    ULONG STDMETHODCALLTYPE Release() override {return 1;}
    // The host only opens, draws and releases it.
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** v) override {if(v)*v=nullptr;return E_NOINTERFACE;}
    void STDMETHODCALLTYPE GetFactory(ID2D1Factory** v) const override {*v=nullptr;}
    HRESULT STDMETHODCALLTYPE Stream(ID2D1GeometrySink*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetSegmentCount(UINT32*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetFigureCount(UINT32*) const override {return E_NOTIMPL;}
    using Matrix=const D2D1_MATRIX_3X2_F*;
    using Simple=ID2D1SimplifiedGeometrySink*;
    HRESULT STDMETHODCALLTYPE GetBounds(Matrix,D2D1_RECT_F*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetWidenedBounds(FLOAT,ID2D1StrokeStyle*,Matrix,FLOAT,D2D1_RECT_F*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE StrokeContainsPoint(D2D1_POINT_2F,FLOAT,ID2D1StrokeStyle*,Matrix,FLOAT,BOOL*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE FillContainsPoint(D2D1_POINT_2F,Matrix,FLOAT,BOOL*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CompareWithGeometry(ID2D1Geometry*,Matrix,FLOAT,D2D1_GEOMETRY_RELATION*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION,Matrix,FLOAT,Simple) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Tessellate(Matrix,FLOAT,ID2D1TessellationSink*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CombineWithGeometry(ID2D1Geometry*,D2D1_COMBINE_MODE,Matrix,FLOAT,Simple) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Outline(Matrix,FLOAT,Simple) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE ComputeArea(Matrix,FLOAT,FLOAT*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE ComputeLength(Matrix,FLOAT,FLOAT*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE ComputePointAtLength(FLOAT,Matrix,FLOAT,D2D1_POINT_2F*,D2D1_POINT_2F*) const override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Widen(FLOAT,ID2D1StrokeStyle*,Matrix,FLOAT,Simple) const override {return E_NOTIMPL;}
};
// Draws glyph outlines on the GPU without Direct2D. Every glyph is drawn from its outline each time;
// the mask is only scratch space between the two passes of one flush.
struct TextPainter {
    template<class T>using Ptr=Microsoft::WRL::ComPtr<T>;
    static constexpr UINT side=2048,ringBytes=4u<<20;
    struct Edge { float x0,y0,x1,y1,right,radius; };
    struct Glyph { float x0,y0,x1,y1,dx,dy,w,h; D2D1_COLOR_F fill,stroke; };

    // Turns curves into segments that stay within 1/16 pixel of the transformed outline.
    struct Flatten final : ID2D1GeometrySink {
        std::vector<Edge>& out;
        const D2D1_MATRIX_3X2_F m;
        D2D1_POINT_2F start{},last{};
        bool valid=true;
        Flatten(std::vector<Edge>& edges,const D2D1_MATRIX_3X2_F& matrix):out(edges),m(matrix){}
        D2D1_POINT_2F at(D2D1_POINT_2F p) const {return {p.x*m._11+p.y*m._21+m._31,p.x*m._12+p.y*m._22+m._32};}
        void to(D2D1_POINT_2F p){out.push_back({last.x,last.y,p.x,p.y,0,0});last=p;}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** v) override {
            if(!v)return E_POINTER;
            *v=nullptr;
            if(id!=__uuidof(IUnknown) && id!=__uuidof(ID2D1SimplifiedGeometrySink) && id!=__uuidof(ID2D1GeometrySink))return E_NOINTERFACE;
            *v=static_cast<ID2D1GeometrySink*>(this);return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override {return 2;}
        ULONG STDMETHODCALLTYPE Release() override {return 1;}
        void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
        void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
        void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p,D2D1_FIGURE_BEGIN) override {start=last=at(p);}
        void STDMETHODCALLTYPE AddLine(D2D1_POINT_2F p) override {to(at(p));}
        void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* p,UINT32 n) override {while(n--)to(at(*p++));}
        void STDMETHODCALLTYPE AddBezier(const D2D1_BEZIER_SEGMENT* b) override {
            const auto a=last,c=at(b->point1),d=at(b->point2),e=at(b->point3);
            const float w=std::max(std::abs(a.x-2*c.x+d.x),std::abs(c.x-2*d.x+e.x)),
                        h=std::max(std::abs(a.y-2*c.y+d.y),std::abs(c.y-2*d.y+e.y)),bend=std::sqrt(w*w+h*h);
            if(!(bend<1e6f)){valid=false;return;}
            const int n=std::clamp(int(std::ceil(std::sqrt(.75f*bend*16))),1,64);
            for(int i=1;i<n;i++){
                const float t=float(i)/n,u=1-t,p=u*u*u,q=3*u*u*t,r=3*u*t*t,s=t*t*t;
                to({p*a.x+q*c.x+r*d.x+s*e.x,p*a.y+q*c.y+r*d.y+s*e.y});
            }
            to(e);
        }
        void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* b,UINT32 n) override {while(n--)AddBezier(b++);}
        // Glyph outlines have only lines and cubic curves.
        void STDMETHODCALLTYPE AddQuadraticBezier(const D2D1_QUADRATIC_BEZIER_SEGMENT*) override {valid=false;}
        void STDMETHODCALLTYPE AddQuadraticBeziers(const D2D1_QUADRATIC_BEZIER_SEGMENT*,UINT32) override {valid=false;}
        void STDMETHODCALLTYPE AddArc(const D2D1_ARC_SEGMENT*) override {valid=false;}
        void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override {if(last.x!=start.x || last.y!=start.y)to(start);}
        HRESULT STDMETHODCALLTYPE Close() override {return S_OK;}
    };

    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext1> dc;
    Ptr<ID3DDeviceContextState> state;
    Ptr<ID3D11VertexShader> fillVs,strokeVs,glyphVs;
    Ptr<ID3D11PixelShader> fillPs,strokePs,glyphPs;
    Ptr<ID3D11InputLayout> edgeLayout,glyphLayout;
    Ptr<ID3D11BlendState> add,nearest,over;
    Ptr<ID3D11RasterizerState> raster;
    Ptr<ID3D11Buffer> ring;
    Ptr<ID3D11RenderTargetView> maskTarget;
    Ptr<ID3D11ShaderResourceView> mask;
    std::vector<Edge> scratch,edges;
    std::vector<Glyph> glyphs;
    UINT cursor{},x{},y{},row{};
    bool dirty=true,stroked=false;
    ID3D11Texture2D* target{};
    float width{},height{};

    bool init(ID3D11Device* dev){
        if(device.Get()==dev)return true;
        *this={};
        Ptr<ID3D11DeviceContext> immediate;
        dev->GetImmediateContext(&immediate);
        Ptr<ID3D11Device1> dev1;
        if(FAILED(immediate.As(&dc)) || FAILED(dev->QueryInterface(IID_PPV_ARGS(&dev1))))return false;
        const auto level=dev->GetFeatureLevel();
        const UINT single=dev->GetCreationFlags()&D3D11_CREATE_DEVICE_SINGLETHREADED?D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED:0;
        const D3D11_INPUT_ELEMENT_DESC edge[]{
            {"EDGE",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D11_INPUT_PER_INSTANCE_DATA,1},
            {"EXTENT",0,DXGI_FORMAT_R32G32_FLOAT,0,16,D3D11_INPUT_PER_INSTANCE_DATA,1}};
        const D3D11_INPUT_ELEMENT_DESC cell[]{
            {"RECT",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D11_INPUT_PER_INSTANCE_DATA,1},
            {"MOVE",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,16,D3D11_INPUT_PER_INSTANCE_DATA,1},
            {"FILL",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,32,D3D11_INPUT_PER_INSTANCE_DATA,1},
            {"STROKE",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,48,D3D11_INPUT_PER_INSTANCE_DATA,1}};
        auto blend=[&](D3D11_BLEND keep,D3D11_BLEND_OP op,UINT8 channels,ID3D11BlendState** out){
            D3D11_BLEND_DESC d{};
            d.RenderTarget[0]={TRUE,D3D11_BLEND_ONE,keep,op,D3D11_BLEND_ONE,keep,op,channels};
            return dev->CreateBlendState(&d,out);
        };
        D3D11_RASTERIZER_DESC r{D3D11_FILL_SOLID,D3D11_CULL_NONE};
        r.DepthClipEnable=TRUE;
        const D3D11_BUFFER_DESC buffer{ringBytes,D3D11_USAGE_DYNAMIC,D3D11_BIND_VERTEX_BUFFER,D3D11_CPU_ACCESS_WRITE};
        const D3D11_TEXTURE2D_DESC texture{side,side,1,1,DXGI_FORMAT_R16G16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,
            D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE};
        Ptr<ID3D11Texture2D> image;
        if(FAILED(dev1->CreateDeviceContextState(single,&level,1,D3D11_SDK_VERSION,__uuidof(ID3D11Device),nullptr,&state)) ||
           FAILED(dev->CreateVertexShader(fillEdgeCode,sizeof fillEdgeCode,nullptr,&fillVs)) ||
           FAILED(dev->CreatePixelShader(fillAreaCode,sizeof fillAreaCode,nullptr,&fillPs)) ||
           FAILED(dev->CreateVertexShader(strokeEdgeCode,sizeof strokeEdgeCode,nullptr,&strokeVs)) ||
           FAILED(dev->CreatePixelShader(strokeAreaCode,sizeof strokeAreaCode,nullptr,&strokePs)) ||
           FAILED(dev->CreateVertexShader(glyphCode,sizeof glyphCode,nullptr,&glyphVs)) ||
           FAILED(dev->CreatePixelShader(glyphColorCode,sizeof glyphColorCode,nullptr,&glyphPs)) ||
           FAILED(dev->CreateInputLayout(edge,2,fillEdgeCode,sizeof fillEdgeCode,&edgeLayout)) ||
           FAILED(dev->CreateInputLayout(cell,4,glyphCode,sizeof glyphCode,&glyphLayout)) ||
           FAILED(blend(D3D11_BLEND_ONE,D3D11_BLEND_OP_ADD,D3D11_COLOR_WRITE_ENABLE_RED,&add)) ||
           FAILED(blend(D3D11_BLEND_ONE,D3D11_BLEND_OP_MAX,D3D11_COLOR_WRITE_ENABLE_GREEN,&nearest)) ||
           FAILED(blend(D3D11_BLEND_INV_SRC_ALPHA,D3D11_BLEND_OP_ADD,D3D11_COLOR_WRITE_ENABLE_ALL,&over)) ||
           FAILED(dev->CreateRasterizerState(&r,&raster)) ||
           FAILED(dev->CreateBuffer(&buffer,nullptr,&ring)) ||
           FAILED(dev->CreateTexture2D(&texture,nullptr,&image)) ||
           FAILED(dev->CreateRenderTargetView(image.Get(),nullptr,&maskTarget)) ||
           FAILED(dev->CreateShaderResourceView(image.Get(),nullptr,&mask)))return false;
        device=dev;
        return true;
    }
    bool begin(ID3D11Texture2D* texture){
        Ptr<ID3D11Device> owner;
        texture->GetDevice(&owner);
        if(!init(owner.Get()))return false;
        D3D11_TEXTURE2D_DESC d;
        texture->GetDesc(&d);
        target=texture;width=float(d.Width);height=float(d.Height);
        return true;
    }
    // False means the caller has to draw this outline itself. Nothing was added then.
    bool draw(ID2D1PathGeometry* path,const D2D1_MATRIX_3X2_F& matrix,const D2D1_COLOR_F& fill,const D2D1_COLOR_F& stroke,float lineWidth){
        scratch.clear();
        Flatten sink(scratch,matrix);
        return SUCCEEDED(path->Stream(&sink)) && sink.valid && place(fill,stroke,lineWidth);
    }
    bool draw(const GlyphOutline& glyph,const D2D1_MATRIX_3X2_F& matrix,const D2D1_COLOR_F& fill,const D2D1_COLOR_F& stroke,float lineWidth){
        scratch.clear();
        Flatten sink(scratch,matrix);
        glyph.replay(sink);
        return sink.valid && place(fill,stroke,lineWidth);
    }
    bool place(const D2D1_COLOR_F& fill,const D2D1_COLOR_F& stroke,float lineWidth){
        if(scratch.empty())return true;
        float x0=1e9f,y0=1e9f,x1=-1e9f,y1=-1e9f;
        for(auto& e:scratch){
            // The outline is closed, so every point starts one segment.
            if(!(std::abs(e.x0)<1e6f && std::abs(e.y0)<1e6f))return false;
            x0=std::min(x0,e.x0);x1=std::max(x1,e.x0);
            y0=std::min(y0,e.y0);y1=std::max(y1,e.y0);
        }
        const float radius=lineWidth/2,pad=radius>0?std::ceil(radius+1):0;
        x0=std::floor(x0)-pad;y0=std::floor(y0)-pad;x1=std::ceil(x1)+pad;y1=std::ceil(y1)+pad;
        if(x1<=0 || y1<=0 || x0>=width || y0>=height)return true;
        if(x1-x0>side || y1-y0>side || scratch.size()*sizeof(Edge)>ringBytes/2)return false;
        const UINT w=UINT(x1-x0),h=UINT(y1-y0);
        if((edges.size()+scratch.size())*sizeof(Edge)+(glyphs.size()+1)*sizeof(Glyph)>ringBytes)flush();
        if(x+w>side){x=0;y+=row;row=0;}
        if(y+h>side){flush();x=y=row=0;dirty=true;}
        const float dx=x-x0,dy=y-y0;
        // A level edge has no area beside it, so it only counts for the outline.
        for(auto e:scratch)if(radius>0 || e.y0!=e.y1)edges.push_back({e.x0+dx,e.y0+dy,e.x1+dx,e.y1+dy,x1-pad+dx,radius});
        glyphs.push_back({x0,y0,x1,y1,dx,dy,width,height,fill,stroke});
        stroked|=radius>0;
        x+=w;row=std::max(row,h);
        return true;
    }
    // Submits everything added since the last flush. Later glyphs cover earlier ones like in the host.
    void flush(){
        if(glyphs.empty())return;
        const UINT edgeBytes=UINT(edges.size()*sizeof(Edge)),glyphBytes=UINT(glyphs.size()*sizeof(Glyph));
        if(cursor+edgeBytes+glyphBytes>ringBytes)cursor=0;
        Ptr<ID3D11RenderTargetView> output;
        D3D11_MAPPED_SUBRESOURCE m{};
        views.get(target,output.GetAddressOf(),[&](auto out){device->CreateRenderTargetView(target,nullptr,out);});
        if(output &&
           SUCCEEDED(dc->Map(ring.Get(),0,cursor?D3D11_MAP_WRITE_NO_OVERWRITE:D3D11_MAP_WRITE_DISCARD,0,&m))){
            memcpy(static_cast<BYTE*>(m.pData)+cursor,edges.data(),edgeBytes);
            memcpy(static_cast<BYTE*>(m.pData)+cursor+edgeBytes,glyphs.data(),glyphBytes);
            dc->Unmap(ring.Get(),0);
            // The host keeps its own state on this context. Direct2D isolates itself the same way.
            Ptr<ID3DDeviceContextState> host;
            dc->SwapDeviceContextState(state.Get(),&host);
            auto pass=[&](ID3D11VertexShader* vs,ID3D11PixelShader* ps,ID3D11BlendState* blend,size_t count){
                dc->VSSetShader(vs,nullptr,0);
                dc->PSSetShader(ps,nullptr,0);
                dc->OMSetBlendState(blend,nullptr,~0u);
                dc->DrawInstanced(4,UINT(count),0,0);
            };
            auto input=[&](ID3D11InputLayout* layout,UINT stride,UINT offset){
                dc->IASetInputLayout(layout);
                dc->IASetVertexBuffers(0,1,ring.GetAddressOf(),&stride,&offset);
            };
            const D3D11_VIEWPORT whole{0,0,float(side),float(side),0,1},view{0,0,width,height,0,1};
            dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            dc->RSSetState(raster.Get());
            if(dirty){
                const float zero[4]{};
                dc->ClearRenderTargetView(maskTarget.Get(),zero);
                dirty=false;
            }
            dc->OMSetRenderTargets(1,maskTarget.GetAddressOf(),nullptr);
            dc->RSSetViewports(1,&whole);
            input(edgeLayout.Get(),sizeof(Edge),cursor);
            pass(fillVs.Get(),fillPs.Get(),add.Get(),edges.size());
            if(stroked)pass(strokeVs.Get(),strokePs.Get(),nearest.Get(),edges.size());
            dc->OMSetRenderTargets(1,output.GetAddressOf(),nullptr);
            dc->PSSetShaderResources(0,1,mask.GetAddressOf());
            dc->RSSetViewports(1,&view);
            input(glyphLayout.Get(),sizeof(Glyph),cursor+edgeBytes);
            pass(glyphVs.Get(),glyphPs.Get(),over.Get(),glyphs.size());
            ID3D11ShaderResourceView* none{};
            dc->PSSetShaderResources(0,1,&none);
            dc->OMSetRenderTargets(0,nullptr,nullptr);
            dc->SwapDeviceContextState(host.Get(),nullptr);
            cursor+=edgeBytes+glyphBytes;
        }
        edges.clear();glyphs.clear();
        stroked=false;
    }
};
}
