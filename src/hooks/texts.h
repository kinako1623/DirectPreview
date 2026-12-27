#pragma once
#include "state.h"
namespace {
using Text=host::Layout<See<0x1f7fd0,0x1bc>,See<0x1f8cd0,0x118>,See<0x1f9600,0x3a0>,See<0x1f7d80,0x410>>;
using Drawing=host::Layout<See<0x29bad0,0x158>,See<0x29ce30,0x158>>; // has the Direct2D factory
// The host widens every glyph outline with Direct2D on the CPU and opens and flushes a target per text
// object. While a text is laid out here its outlines go to TextPainter instead. Direct2D opens on the same
// picture only if something else comes up (emoji, images, strikethrough, a sharp outline) and draws the rest.
struct Canvas { ID2D1Bitmap1* bitmap; ID2D1DeviceContext* dc; };
struct TextPass;
thread_local TextPass* textPass{};
void watchOutlines(ID2D1Factory* factory);
struct TextPass {
    FigureBuffer* out;
    Canvas canvas{};
    preview::ComPtr<ID2D1Multithread> guard;
    std::unique_lock<std::mutex> lock{figureGate,std::defer_lock};
    bool native=false;
    explicit TextPass(FigureBuffer* target):out(target){
        canvas.dc=field<ID2D1DeviceContext*>(field<void*>(host::at<0x5c2918>()),Service::at<0x120>());
        const auto factory=field<ID2D1Factory*>(field<void*>(host::at<0x5c2808>()),Drawing::at<0x158>());
        factory->QueryInterface(IID_PPV_ARGS(&guard));
        // Direct2D's lock first: the UI thread can hold it, but never asks for it under figureGate.
        guard->Enter();
        lock.lock();
        watchOutlines(factory);
        if(watching && textPainter.begin(out->texture()))textPass=this;
    }
    void open(){
        if(native)return;
        textPainter.flush();
        reinterpret_cast<Canvas*(*)(Canvas*,FigureBuffer*)>(host::at<0x1ebc40>())(&canvas,out);
        canvas.dc->SetTarget(canvas.bitmap);
        canvas.dc->BeginDraw();
        native=true;
    }
    // Also runs if the host throws, like its own cleanup.
    ~TextPass(){
        textPass=nullptr;
        if(native)canvas.dc->EndDraw();
        else textPainter.flush();
        if(canvas.bitmap){canvas.dc->SetTarget(nullptr);canvas.bitmap->Release();}
        guard->Leave();
    }
};
using RenderText=void(*)(BYTE*,FigureBuffer*);
RenderText textOriginal{};
void renderText(BYTE* text,FigureBuffer* out){
    const auto site=_ReturnAddress();
    // All three callers have just cleared the picture: a text, one split into characters and a script.
    if((site!=host::at<0x1bbb07>() && site!=host::at<0x1bca06>() && site!=host::at<0x27a359>()) || !gpuTexts || !watching || !direct ||
       !out->texture() || !field<int>(text,Text::at<0x1bc>()))return textOriginal(text,out);
    {
        TextPass pass(out);
        if(textPass){
            reinterpret_cast<void(*)(BYTE*,Canvas*)>(host::at<0x1f8100>())(text,&pass.canvas);
            ++stats.texts;
            stats.mixedTexts+=pass.native;
            return;
        }
    }
    textOriginal(text,out);
}
D2D1_COLOR_F brushColor(ID2D1Brush* brush){
    if(!brush)return {};
    auto c=static_cast<ID2D1SolidColorBrush*>(brush)->GetColor(); // the host makes no other kind for text
    c.a*=brush->GetOpacity();
    return c;
}
// The host asks Direct2D for an empty geometry per glyph, lets DirectWrite fill it, draws it and drops it.
// Hand it ours at that one call instead.
preview::GlyphOutline glyphOutline; // under figureGate, like the painter
std::atomic<bool> directOutlines{true};
bool knownOutlineCall=false;
using CreatePath=HRESULT(STDMETHODCALLTYPE*)(ID2D1Factory*,ID2D1PathGeometry**);
CreatePath createPathOriginal{};
HRESULT STDMETHODCALLTYPE createPath(ID2D1Factory* factory,ID2D1PathGeometry** out){
    if(_ReturnAddress()!=host::at<0x1f8da6>() || !textPass || textPass->native || !directOutlines)return createPathOriginal(factory,out);
    *out=&glyphOutline;
    return S_OK;
}
void watchOutlines(ID2D1Factory* factory){
    if(createPathOriginal || !knownOutlineCall)return;
    auto slot=*reinterpret_cast<CreatePath**>(factory)+10; // ID2D1Factory::CreatePathGeometry
    DWORD old{};
    if(!VirtualProtect(slot,sizeof *slot,PAGE_READWRITE,&old))return;
    createPathOriginal=*slot;
    InterlockedExchangePointer(reinterpret_cast<void**>(slot),reinterpret_cast<void*>(createPath));
    VirtualProtect(slot,sizeof *slot,old,&old);
}
using DrawOutline=void(*)(Canvas*,ID2D1Geometry*,ID2D1Brush*,float,float,ID2D1Brush*,float,ID2D1StrokeStyle*,const D2D1_MATRIX_3X2_F*);
DrawOutline outlineOriginal{};
void drawOutline(Canvas* canvas,ID2D1Geometry* shape,ID2D1Brush* fill,float x,float y,
                 ID2D1Brush* line,float width,ID2D1StrokeStyle* style,const D2D1_MATRIX_3X2_F* transform){
    const bool ours=shape==&glyphOutline;
    if(textPass && !textPass->native){
        if(!(width>0))line=nullptr;
        D2D1_MATRIX_3X2_F m{1,0,0,1,0,0};
        if(transform)m=*transform;
        m._31+=x;m._32+=y;
        preview::ComPtr<ID2D1PathGeometry> path;
        const bool round=!line || (style && style->GetLineJoin()==D2D1_LINE_JOIN_ROUND && style->GetDashStyle()==D2D1_DASH_STYLE_SOLID);
        if(round && (ours?textPainter.draw(glyphOutline,m,brushColor(fill),brushColor(line),line?width:0):
                     SUCCEEDED(shape->QueryInterface(IID_PPV_ARGS(&path))) &&
                     textPainter.draw(path.Get(),m,brushColor(fill),brushColor(line),line?width:0)))return;
        textPass->open();
    }
    preview::ComPtr<ID2D1PathGeometry> real;
    if(ours){
        if(FAILED(createPathOriginal(field<ID2D1Factory*>(field<void*>(host::at<0x5c2808>()),Drawing::at<0x158>()),&real)) || !glyphOutline.copyTo(real.Get()))return;
        shape=real.Get();
    }
    outlineOriginal(canvas,shape,fill,x,y,line,width,style,transform);
}
using ColorGlyph=bool(*)(BYTE*,float,float);
ColorGlyph colorOriginal{};
bool colorGlyph(BYTE* text,float x,float y){
    if(textPass && !textPass->native){
        auto font=reinterpret_cast<IUnknown*(*)(BYTE*)>(host::at<0x1feee0>())(text+(field<void*>(text,Text::at<0x118>())?Text::at<0x118>():0x58));
        preview::ComPtr<IDWriteFontFace2> face;
        if(SUCCEEDED(font->QueryInterface(IID_PPV_ARGS(&face))) && !face->IsColorFont())return false;
        textPass->open();
    }
    return colorOriginal(text,x,y);
}
using TextImage=void(*)(BYTE*,float,float);
TextImage imageOriginal{};
void textImage(BYTE* text,float x,float y){
    if(textPass && field<void*>(text,Text::at<0x3a0>()))textPass->open();
    imageOriginal(text,x,y);
}
using StrikeLine=void(*)(BYTE*);
StrikeLine strikeOriginal{};
void strikeLine(BYTE* text){
    if(textPass && field<BYTE>(text,Text::at<0x410>()))textPass->open();
    strikeOriginal(text);
}
}
