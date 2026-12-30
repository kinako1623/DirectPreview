#pragma once
#include <d2d1_1.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>
#include "curves.h"
#include "host_state.h"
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
    struct Sink final : ID2D1GeometrySink {
        Row<Curve> curves;   // of all figures, each closed
        Row<UINT32> figures; // where they start
        D2D1_FILL_MODE mode{};
        bool valid=true;
        bool open=false; // a figure was not closed. Filling closes it all the same
        void clear(){curves.clear();figures.clear();valid=true;open=false;}
        void line(D2D1_POINT_2F to){*curves.add(1)=Curve::line(at,to);at=to;}
        void curve(D2D1_POINT_2F b,D2D1_POINT_2F c,D2D1_POINT_2F to){*curves.add(1)={at,b,c,to};at=to;}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** v) override {
            if(!v)return E_POINTER;
            *v=nullptr;
            if(id!=__uuidof(IUnknown) && id!=__uuidof(ID2D1SimplifiedGeometrySink) && id!=__uuidof(ID2D1GeometrySink))return E_NOINTERFACE;
            *v=static_cast<ID2D1GeometrySink*>(this);return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override {return 2;}
        ULONG STDMETHODCALLTYPE Release() override {return 1;}
        void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE m) override {mode=m;}
        void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p,D2D1_FIGURE_BEGIN begin) override {
            valid=valid && begin==D2D1_FIGURE_BEGIN_FILLED;
            *figures.add(1)=UINT32(curves.size());
            start=at=p;
        }
        void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* p,UINT32 n) override {
            if(!n)return;
            __m128 from=Curve::twice(at);
            for(auto to=curves.add(n);n--;p++,to++){
                const __m128 next=Curve::twice(*p);
                Curve::line(from,next,to);
                from=next;
            }
            at=p[-1];
        }
        void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* b,UINT32 n) override {
            for(auto to=curves.add(n);n--;b++,to++){
                to->points[0]=at;
                memcpy(to->points+1,b,sizeof *b);
                at=b->point3;
            }
        }
        void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END end) override {
            open|=end!=D2D1_FIGURE_END_CLOSED;
            if(at.x!=start.x || at.y!=start.y)line(start);
        }
        void STDMETHODCALLTYPE AddLine(D2D1_POINT_2F p) override {line(p);}
        void STDMETHODCALLTYPE AddBezier(const D2D1_BEZIER_SEGMENT* b) override {AddBeziers(b,1);}
        HRESULT STDMETHODCALLTYPE Close() override {return S_OK;}
        // DirectWrite gives filled, closed figures of lines and cubic curves. The rest is for the figures of the host.
        void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT flags) override {open|=(flags&D2D1_PATH_SEGMENT_FORCE_UNSTROKED)!=0;}
        void STDMETHODCALLTYPE AddQuadraticBezier(const D2D1_QUADRATIC_BEZIER_SEGMENT* q) override {
            const auto between=[&](D2D1_POINT_2F p){return D2D1_POINT_2F{p.x+(q->point1.x-p.x)*2/3,p.y+(q->point1.y-p.y)*2/3};};
            curve(between(at),between(q->point2),q->point2);
        }
        void STDMETHODCALLTYPE AddQuadraticBeziers(const D2D1_QUADRATIC_BEZIER_SEGMENT* q,UINT32 n) override {while(n--)AddQuadraticBezier(q++);}
        // Pieces of 60 degrees at most, which are off by a 40000th of the radius.
        void STDMETHODCALLTYPE AddArc(const D2D1_ARC_SEGMENT* arc) override {
            constexpr float third=1.04719755f;
            const auto from=at,to=arc->point;
            float rx=std::abs(arc->size.width),ry=std::abs(arc->size.height);
            if(!(rx>0 && ry>0) || (from.x==to.x && from.y==to.y))return line(to);
            float c=1,s=0;
            if(arc->rotationAngle!=0){const float a=arc->rotationAngle*(third/60);c=std::cos(a);s=std::sin(a);}
            // Half of the way, on a circle of radius 1. A longer one than the circle allows makes the circle larger.
            const float hx=(from.x-to.x)/2,hy=(from.y-to.y)/2;
            float x=(c*hx+s*hy)/rx,y=(c*hy-s*hx)/ry;
            const float length=x*x+y*y;
            float ex=x,ey=y,turn=3*third; // the start, seen from the middle, and the way from there
            if(length>.999999f){
                const float grow=std::sqrt(length);
                rx*=grow;ry*=grow;ex/=grow;ey/=grow;
                x=ex;y=ey;
            }
            else{
                const float off=std::sqrt((1-length)/length)*((arc->arcSize==D2D1_ARC_SIZE_LARGE)==(arc->sweepDirection==D2D1_SWEEP_DIRECTION_CLOCKWISE)?1.f:-1.f);
                ex=x+off*y;ey=y-off*x; // the middle is at -off*y, off*x from half of the way
                turn=2*std::asin(std::min(std::sqrt(length),1.f));
                if(arc->arcSize==D2D1_ARC_SIZE_LARGE)turn=6*third-turn;
            }
            const float way=arc->sweepDirection==D2D1_SWEEP_DIRECTION_CLOCKWISE?1.f:-1.f;
            const auto place=[&](float px,float py){return D2D1_POINT_2F{c*rx*px-s*ry*py,s*rx*px+c*ry*py};};
            const auto v=place(ex,ey),u=place(-ey*way,ex*way);
            const D2D1_POINT_2F middle{from.x-v.x,from.y-v.y};
            const int n=std::max(1,int(std::ceil(turn/third-1e-3f)));
            float co=.5f,si=.8660254f,reach=.3572656f; // for 60 degrees
            if(turn!=3*third){const float a=turn/n;co=std::cos(a);si=std::sin(a);reach=std::tan(a/4)*4/3;}
            float cu=1,su=0;
            for(int i=0;i<n;i++){
                const float cn=cu*co-su*si,sn=su*co+cu*si;
                const auto on=[&](float p,float q){return D2D1_POINT_2F{middle.x+v.x*p+u.x*q,middle.y+v.y*p+u.y*q};};
                curve(on(cu-reach*su,su+reach*cu),on(cn+reach*sn,sn-reach*cn),i+1<n?on(cn,sn):to);
                cu=cn;su=sn;
            }
        }
    private:
        D2D1_POINT_2F start{},at{};
    } sink;
    bool polygon(const D2D1_POINT_2F* p,UINT32 n){
        sink.BeginFigure(p[0],D2D1_FIGURE_BEGIN_FILLED);
        sink.AddLines(p+1,n-1);
        sink.EndFigure(D2D1_FIGURE_END_CLOSED);
        return true;
    }
    // For the outlines Direct2D has to draw after all.
    bool copyTo(ID2D1PathGeometry* path) const {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> to;
        if(FAILED(path->Open(&to)))return false;
        to->SetFillMode(sink.mode);
        for(size_t f=0;f<sink.figures.size();f++){
            const size_t from=sink.figures[f],end=f+1<sink.figures.size()?sink.figures[f+1]:sink.curves.size();
            if(from==end)continue;
            to->BeginFigure(sink.curves[from].points[0],D2D1_FIGURE_BEGIN_FILLED);
            for(size_t i=from;i<end;i++){
                const auto& c=sink.curves[i];
                if(c.isLine())to->AddLine(c.points[3]);
                else to->AddBezier(reinterpret_cast<const D2D1_BEZIER_SEGMENT*>(c.points+1));
            }
            to->EndFigure(D2D1_FIGURE_END_CLOSED);
        }
        return SUCCEEDED(to->Close());
    }
    HRESULT STDMETHODCALLTYPE Open(ID2D1GeometrySink** v) override {sink.clear();*v=&sink;return S_OK;}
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
    // The vertex shader cuts a curve into straight edges. middle: a pixel column through the middle of the letter.
    // An edge fills only what is between itself and that column. As every figure is closed, the rest cancels out.
    struct Part { Curve curve; float middle,radius; };
    struct Glyph { float x0,y0,x1,y1,dx,dy,w,h; D2D1_COLOR_F fill,stroke; };

    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext> dc;
    Ptr<ID3D11VertexShader> fillVs,strokeVs,glyphVs;
    Ptr<ID3D11PixelShader> fillPs,strokePs,glyphPs;
    Ptr<ID3D11InputLayout> edgeLayout,glyphLayout;
    Ptr<ID3D11BlendState> add,nearest,over;
    Ptr<ID3D11RasterizerState> raster;
    Ptr<ID3D11Buffer> ring,corners;
    Ptr<ID3D11RenderTargetView> maskTarget;
    Ptr<ID3D11ShaderResourceView> mask;
    Row<Part> parts;
    std::vector<Glyph> glyphs;
    float bends[4]{}; // the largest second differences of all curves: how many edges the longest one needs
    GlyphOutline streamed;
    UINT cursor{},x{},y{},row{};
    bool dirty=true,stroked=false;
    Ptr<ID3D11RenderTargetView> output; // from begin() to end()
    bool lost=false;
    float width{},height{};

    bool init(ID3D11Device* dev){
        if(device.Get()==dev)return true;
        *this={};
        dev->GetImmediateContext(&dc);
        const D3D11_INPUT_ELEMENT_DESC edge[]{
            {"CURVE",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D11_INPUT_PER_INSTANCE_DATA,1},
            {"CURVE",1,DXGI_FORMAT_R32G32B32A32_FLOAT,0,16,D3D11_INPUT_PER_INSTANCE_DATA,1},
            {"EXTENT",0,DXGI_FORMAT_R32G32_FLOAT,0,32,D3D11_INPUT_PER_INSTANCE_DATA,1}};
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
        // Two triangles for each of the 64 quads that a curve takes at most. They share two of their corners.
        UINT16 order[64*6];
        for(UINT i=0;i<std::size(order);i++)order[i]=UINT16(i/6*4+"\0\1\2\2\1\3"[i%6]);
        const D3D11_BUFFER_DESC indices{sizeof order,D3D11_USAGE_IMMUTABLE,D3D11_BIND_INDEX_BUFFER};
        const D3D11_SUBRESOURCE_DATA orderData{order};
        Ptr<ID3D11Texture2D> image;
        if(FAILED(dev->CreateVertexShader(fillEdgeCode,sizeof fillEdgeCode,nullptr,&fillVs)) ||
           FAILED(dev->CreatePixelShader(fillAreaCode,sizeof fillAreaCode,nullptr,&fillPs)) ||
           FAILED(dev->CreateVertexShader(strokeEdgeCode,sizeof strokeEdgeCode,nullptr,&strokeVs)) ||
           FAILED(dev->CreatePixelShader(strokeAreaCode,sizeof strokeAreaCode,nullptr,&strokePs)) ||
           FAILED(dev->CreateVertexShader(glyphCode,sizeof glyphCode,nullptr,&glyphVs)) ||
           FAILED(dev->CreatePixelShader(glyphColorCode,sizeof glyphColorCode,nullptr,&glyphPs)) ||
           FAILED(dev->CreateInputLayout(edge,3,fillEdgeCode,sizeof fillEdgeCode,&edgeLayout)) ||
           FAILED(dev->CreateInputLayout(cell,4,glyphCode,sizeof glyphCode,&glyphLayout)) ||
           FAILED(blend(D3D11_BLEND_ONE,D3D11_BLEND_OP_ADD,D3D11_COLOR_WRITE_ENABLE_RED,&add)) ||
           FAILED(blend(D3D11_BLEND_ONE,D3D11_BLEND_OP_MAX,D3D11_COLOR_WRITE_ENABLE_GREEN,&nearest)) ||
           FAILED(blend(D3D11_BLEND_INV_SRC_ALPHA,D3D11_BLEND_OP_ADD,D3D11_COLOR_WRITE_ENABLE_ALL,&over)) ||
           FAILED(dev->CreateRasterizerState(&r,&raster)) ||
           FAILED(dev->CreateBuffer(&buffer,nullptr,&ring)) ||
           FAILED(dev->CreateBuffer(&indices,&orderData,&corners)) ||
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
        width=float(d.Width);height=float(d.Height);
        lost=false;
        views.get(texture,output.ReleaseAndGetAddressOf(),[&](auto out){device->CreateRenderTargetView(texture,nullptr,out);});
        return output!=nullptr;
    }
    // After the last flush. False if the GPU did not take all of the glyphs. The picture is empty again then.
    bool end(){
        const float none[4]{};
        if(lost)dc->ClearRenderTargetView(output.Get(),none);
        output.Reset();
        return !lost;
    }
    // False means the caller has to draw this outline itself. Nothing was added then.
    bool draw(ID2D1PathGeometry* path,const D2D1_MATRIX_3X2_F& matrix,const D2D1_COLOR_F& fill,const D2D1_COLOR_F& stroke,float lineWidth){
        streamed.sink.clear();
        return SUCCEEDED(path->Stream(&streamed.sink)) && draw(streamed,matrix,fill,stroke,lineWidth);
    }
    bool draw(const GlyphOutline& glyph,const D2D1_MATRIX_3X2_F& m,const D2D1_COLOR_F& fill,const D2D1_COLOR_F& stroke,float lineWidth){
        const auto from=glyph.sink.curves.data();
        const size_t n=glyph.sink.curves.size();
        if(!glyph.sink.valid)return false;
        if(!n)return true;
        // The curves stay within the box around all of their points.
        const auto at=[&](size_t i){return _mm256_loadu_ps(&from[i].points[0].x);};
        __m256 least=at(0),greatest=least;
        size_t done=1;
        if(n>8){ // four at a time do not wait for each other
            __m256 l[4],g[4];
            for(int k=0;k<4;k++)l[k]=g[k]=at(k);
            for(done=4;done+4<=n;done+=4)for(int k=0;k<4;k++){const __m256 p=at(done+k);l[k]=_mm256_min_ps(l[k],p);g[k]=_mm256_max_ps(g[k],p);}
            least=_mm256_min_ps(_mm256_min_ps(l[0],l[1]),_mm256_min_ps(l[2],l[3]));greatest=_mm256_max_ps(_mm256_max_ps(g[0],g[1]),_mm256_max_ps(g[2],g[3]));
        }
        for(;done<n;done++){least=_mm256_min_ps(least,at(done));greatest=_mm256_max_ps(greatest,at(done));}
        __m128 lo=_mm_min_ps(_mm256_castps256_ps128(least),_mm256_extractf128_ps(least,1)),hi=_mm_max_ps(_mm256_castps256_ps128(greatest),_mm256_extractf128_ps(greatest,1));
        lo=_mm_min_ps(lo,_mm_movehl_ps(lo,lo));hi=_mm_max_ps(hi,_mm_movehl_ps(hi,hi));
        D2D1_POINT_2F low,high;
        {
            float a[4],b[4];
            _mm_storeu_ps(a,lo);_mm_storeu_ps(b,hi);
            const float mx=(a[0]+b[0])/2,my=(a[1]+b[1])/2,ex=(b[0]-a[0])/2,ey=(b[1]-a[1])/2;
            const float cx=mx*m._11+my*m._21+m._31,cy=mx*m._12+my*m._22+m._32,rx=ex*std::abs(m._11)+ey*std::abs(m._21),ry=ex*std::abs(m._12)+ey*std::abs(m._22);
            low={cx-rx,cy-ry};high={cx+rx,cy+ry};
        }
        if(!(low.x>-1e6f && low.y>-1e6f && high.x<1e6f && high.y<1e6f))return false;
        // A little more for what is lost in rounding.
        constexpr float spare=.01f;
        const float radius=lineWidth/2,pad=radius>0?std::ceil(radius+1):0;
        const float x0=std::floor(low.x-spare)-pad,y0=std::floor(low.y-spare)-pad,x1=std::ceil(high.x+spare)+pad,y1=std::ceil(high.y+spare)+pad;
        if(x1<=0 || y1<=0 || x0>=width || y0>=height)return true;
        if(x1-x0>side || y1-y0>side || n*sizeof(Part)>ringBytes/2)return false;
        const UINT w=UINT(x1-x0),h=UINT(y1-y0);
        if((parts.size()+n)*sizeof(Part)+(glyphs.size()+1)*sizeof(Glyph)>ringBytes)flush();
        if(x+w>side){x=0;y+=row;row=0;}
        if(y+h>side){flush();x=y=row=0;dirty=true;}
        const float dx=x-x0,dy=y-y0;
        const __m256 mx=_mm256_setr_ps(m._11,m._12,m._11,m._12,m._11,m._12,m._11,m._12),my=_mm256_setr_ps(m._21,m._22,m._21,m._22,m._21,m._22,m._21,m._22),
            by=_mm256_setr_ps(m._31+dx,m._32+dy,m._31+dx,m._32+dy,m._31+dx,m._32+dy,m._31+dx,m._32+dy);
        const __m256 sign=_mm256_set1_ps(-0.f),two=_mm256_set1_ps(2);
        const __m128 rest=_mm_setr_ps(std::floor((x0+x1)/2)+dx,radius,0,0);
        auto to=parts.add(n);
        __m256 most=_mm256_setzero_ps();
        const auto move=[&](size_t i,Part* to){
            const __m256 p=at(i),q=_mm256_fmadd_ps(_mm256_moveldup_ps(p),mx,_mm256_fmadd_ps(_mm256_movehdup_ps(p),my,by));
            _mm256_storeu_ps(&to->curve.points[0].x,q);
            _mm_storel_pi(reinterpret_cast<__m64*>(&to->middle),rest);
            return q;
        };
        // The second differences of two curves at a time.
        const auto bent=[&](__m256 p,__m256 q){
            const __m256 a=_mm256_permute2f128_ps(p,q,0x20),b=_mm256_permute2f128_ps(p,q,0x31);
            most=_mm256_max_ps(most,_mm256_andnot_ps(sign,_mm256_add_ps(_mm256_fnmadd_ps(_mm256_shuffle_ps(a,b,_MM_SHUFFLE(1,0,3,2)),two,a),b)));
        };
        size_t i=0;
        for(;i+2<=n;i+=2,to+=2){const __m256 p=move(i,to);bent(p,move(i+1,to+1));}
        if(i<n){const __m256 p=move(i,to);bent(p,p);}
        _mm_storeu_ps(bends,_mm_max_ps(_mm_loadu_ps(bends),_mm_max_ps(_mm256_castps256_ps128(most),_mm256_extractf128_ps(most,1))));
        glyphs.push_back({x0,y0,x1,y1,dx,dy,width,height,fill,stroke});
        stroked|=radius>0;
        x+=w;row=std::max(row,h);
        return true;
    }
    // Submits everything added since the last flush. Later glyphs cover earlier ones like in the host.
    void flush(){
        if(glyphs.empty())return;
        const UINT curveBytes=UINT(parts.size()*sizeof(Part)),glyphBytes=UINT(glyphs.size()*sizeof(Glyph));
        if(cursor+curveBytes+glyphBytes>ringBytes)cursor=0;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(dc->Map(ring.Get(),0,cursor?D3D11_MAP_WRITE_NO_OVERWRITE:D3D11_MAP_WRITE_DISCARD,0,&m)))lost=true;
        else{
            memcpy(static_cast<BYTE*>(m.pData)+cursor,parts.data(),curveBytes);
            memcpy(static_cast<BYTE*>(m.pData)+cursor+curveBytes,glyphs.data(),glyphBytes);
            dc->Unmap(ring.Get(),0);
            const HostState host(dc.Get(),true);
            Ptr<ID3D11Buffer> hostIndices;
            DXGI_FORMAT hostFormat{};
            UINT hostOffset{};
            dc->IAGetIndexBuffer(&hostIndices,&hostFormat,&hostOffset);
            // Curves need .75*bend/n/n<1/16. The shader works out how many of these edges each one takes.
            const float bend=std::hypot(std::max(bends[0],bends[2]),std::max(bends[1],bends[3]));
            const UINT most=UINT(std::clamp(std::sqrt(12*bend)+1.01f,1.f,64.f));
            auto pass=[&](ID3D11VertexShader* vs,ID3D11PixelShader* ps,ID3D11BlendState* blend,UINT quads,size_t count){
                dc->VSSetShader(vs,nullptr,0);
                dc->PSSetShader(ps,nullptr,0);
                dc->OMSetBlendState(blend,nullptr,~0u);
                dc->DrawIndexedInstanced(quads*6,UINT(count),0,0,0);
            };
            auto input=[&](ID3D11InputLayout* layout,UINT stride,UINT offset){
                dc->IASetInputLayout(layout);
                dc->IASetVertexBuffers(0,1,ring.GetAddressOf(),&stride,&offset);
            };
            const D3D11_VIEWPORT whole{0,0,float(side),float(side),0,1},view{0,0,width,height,0,1};
            dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            dc->IASetIndexBuffer(corners.Get(),DXGI_FORMAT_R16_UINT,0);
            dc->RSSetState(raster.Get());
            if(dirty){
                const float zero[4]{};
                dc->ClearRenderTargetView(maskTarget.Get(),zero);
                dirty=false;
            }
            dc->OMSetRenderTargets(1,maskTarget.GetAddressOf(),nullptr);
            dc->RSSetViewports(1,&whole);
            input(edgeLayout.Get(),sizeof(Part),cursor);
            pass(fillVs.Get(),fillPs.Get(),add.Get(),most,parts.size());
            if(stroked)pass(strokeVs.Get(),strokePs.Get(),nearest.Get(),most,parts.size());
            dc->OMSetRenderTargets(1,output.GetAddressOf(),nullptr);
            dc->PSSetShaderResources(0,1,mask.GetAddressOf());
            dc->RSSetViewports(1,&view);
            input(glyphLayout.Get(),sizeof(Glyph),cursor+curveBytes);
            pass(glyphVs.Get(),glyphPs.Get(),over.Get(),1,glyphs.size());
            dc->IASetIndexBuffer(hostIndices.Get(),hostFormat,hostOffset);
            cursor+=curveBytes+glyphBytes;
        }
        parts.clear();glyphs.clear();
        memset(bends,0,sizeof bends);
        stroked=false;
    }
};
}
