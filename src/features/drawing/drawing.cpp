#include "drawing.h"
#include "figures.h"
#include "text.h"
#include "tags.h"
#include "host.h"
#include "playback.h"
#include "drawing.hooks.h"
#include <dwrite_2.h>
#include <intrin.h>
#include <mutex>
#include <regex>
#include <unordered_map>
using Microsoft::WRL::ComPtr;
namespace drawing {
// What lasts for one playback, and its lock. Drawing a text holds the lock from its first letter to its last.
struct Painting { preview::FigurePainter figures; preview::TextPainter texts; Counts counts; };
std::mutex figureGate;
Painting painting;
Counts ended;
void turn(bool playing,bool){
    std::lock_guard lock(figureGate);
    if(playing){painting.counts={};return;} // nobody may have told of the end of the last one
    ended=painting.counts;
    painting={};
}
}
namespace shapes {
using drawing::figureGate,drawing::painting;
std::atomic<bool> gpuFigures{false},gpuStrokes{true};
FigureBuffer** drawFigure(Figure* shape,FigureBuffer** out,void* scene,UINT w,UINT h,
                          const float* rgba,float line,BYTE rounded,UINT format){
    auto usual=[&]{return original::drawFigure(shape,out,scene,w,h,rgba,line,rounded,format);};
    if(_ReturnAddress()!=drawnByLoader() || !ours() || !direct || !shape || !out || !rgba ||
       !w || !h || w>16384 || h>16384 || format || shape->kind()==1)return usual();
    const auto service=gpu::service();
    if(!service || service->format()!=DXGI_FORMAT_R16G16B16A16_FLOAT)return usual();
    auto dc=service->context();
    if(!dc)return usual();
    if(!shape->path() || (shape->kind()==2 && (line*2>=w || line*2>=h)))return usual();
    const float offset=shape->kind()==3?0.5f:0.f;
    const float width=w-2*offset,height=h-2*offset;
    const float scale=shape->path()->scale();
    // The host draws a line around a path that is smaller by its width.
    const bool stroked=scale>0 && line*2<std::min(width*scale,height*scale);
    if(gpuFigures && width>0 && height>0 && w<=preview::FigurePainter::side && h<=preview::FigurePainter::side &&
       !(scale>0 && rounded) && (!stroked || gpuStrokes)){
        ComPtr<ID2D1PathGeometry> path;
        const float less=stroked?line/scale:0,from=less*.5f+offset;
        makePath(shape->path(),&path,from,from,width-less,height-less);
        preview::Outline outline(w,h,rgba);
        preview::Stroke stroke;
        if(path && (stroked?stroke.trace(path.Get(),w,h) && stroke.sides(line*.5f,outline):
                    SUCCEEDED(path->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES,nullptr,0.0625f,&outline)) && SUCCEEDED(outline.Close()))){
            std::lock_guard lock(figureGate);
            auto allocate=[&]{
                *out=newBuffer(w,h,DXGI_FORMAT_R16G16B16A16_FLOAT);
                return (*out)->texture();
            };
            const bool painted=ours() && painting.figures.paint(dc,outline.data,allocate);
            // Without a texture there is nothing to hand back. Let the host draw it and handle the
            // shortage. Only the empty holder (136 bytes) is lost.
            if(painted && !(*out)->texture())*out=nullptr;
            else if(painted){
                ++painting.counts.shaderDraws;
                return out;
            }
        }
    }
    auto result=usual();
    std::lock_guard lock(figureGate);
    if(ours())++painting.counts.draws;
    return result;
}
Setting settings[]{
    {IDC_FIGURES,L"Figures",{{"figures",&gpuFigures}},[]{return added;},IDC_DIRECT},
    {IDC_STROKES,L"Strokes",{{"strokes",&gpuStrokes}},[]{return added;},IDC_FIGURES},
};
const Feature feature{.add=add,.settings=settings,.turn=drawing::turn};
}
namespace texts {
using drawing::figureGate,drawing::painting;
std::atomic<bool> gpuTexts{false};
// The host widens every glyph outline with Direct2D on the CPU and opens and flushes a target per text
// object. While a text is laid out here its outlines go to TextPainter instead. Direct2D opens on the same
// picture only if something else comes up. After emoji, images and strikethrough TextPainter goes on with letters
// that have an outline. Without one, or with a sharp or huge one, Direct2D draws the rest.
struct Canvas { ID2D1Bitmap1* bitmap; ID2D1DeviceContext* dc; };
struct TextPass;
thread_local TextPass* textPass{};
struct TextPass {
    FigureBuffer* out;
    Canvas canvas{};
    ComPtr<ID2D1Multithread> guard;
    std::unique_lock<std::mutex> lock{figureGate,std::defer_lock};
    bool begun=false,native=false; // Direct2D has the picture, and is the one that draws
    bool painter=true;             // TextPainter may still draw
    explicit TextPass(FigureBuffer* target):out(target){
        canvas.dc=gpu::service()->canvas();
        const auto factory=drawingService()->factory();
        factory->QueryInterface(IID_PPV_ARGS(&guard));
        // Direct2D's lock first: the UI thread can hold it, but never asks for it under figureGate.
        guard->Enter();
        lock.lock();
        attach::createPath(factory);
        if(ours() && painting.texts.begin(out->texture()))textPass=this;
    }
    void open(){
        if(native)return;
        painting.texts.flush();
        if(!begun){
            openCanvas(&canvas,out);
            canvas.dc->SetTarget(canvas.bitmap);
            canvas.dc->BeginDraw();
        }
        begun=native=true;
    }
    // TextPainter took an outline. What Direct2D has so far comes before it.
    void back(){
        if(!native || painting.texts.glyphs.empty())return;
        canvas.dc->Flush();
        native=false;
    }
    // Also runs if the host throws, like its own cleanup.
    ~TextPass(){
        textPass=nullptr;
        if(!native)painting.texts.flush();
        if(begun)canvas.dc->EndDraw();
        if(canvas.bitmap){canvas.dc->SetTarget(nullptr);canvas.bitmap->Release();}
        guard->Leave();
    }
};
void renderText(Text* text,FigureBuffer* out){
    const auto site=_ReturnAddress();
    // All three callers have just cleared the picture: a text, one split into characters and a script.
    if((site!=whole() && site!=split() && site!=byScript()) || !gpuTexts || !ours() || !direct ||
       !out->texture() || !text->length())return original::renderText(text,out);
    {
        TextPass pass(out);
        if(textPass){
            layOut(text,&pass.canvas);
            ++painting.counts.texts;
            painting.counts.mixedTexts+=pass.begun;
            return;
        }
    }
    original::renderText(text,out);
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
HRESULT createPath(ID2D1Factory* factory,ID2D1PathGeometry** out){
    if(_ReturnAddress()!=asksForPath() || !textPass || !textPass->painter || !directOutlines)return original::createPath(factory,out);
    *out=&glyphOutline;
    return S_OK;
}
void drawOutline(Canvas* canvas,ID2D1Geometry* shape,ID2D1Brush* fill,float x,float y,
                 ID2D1Brush* line,float width,ID2D1StrokeStyle* style,const D2D1_MATRIX_3X2_F* transform){
    const bool ours=shape==&glyphOutline;
    if(textPass && textPass->painter){
        if(!(width>0))line=nullptr;
        D2D1_MATRIX_3X2_F m{1,0,0,1,0,0};
        if(transform)m=*transform;
        m._31+=x;m._32+=y;
        ComPtr<ID2D1PathGeometry> path;
        const bool round=!line || (style && style->GetLineJoin()==D2D1_LINE_JOIN_ROUND && style->GetDashStyle()==D2D1_DASH_STYLE_SOLID);
        // Going back from Direct2D pays off where it would have to widen the outline.
        if(round && (line || !textPass->native) &&
           (ours?painting.texts.draw(glyphOutline,m,brushColor(fill),brushColor(line),line?width:0):
                 SUCCEEDED(shape->QueryInterface(IID_PPV_ARGS(&path))) &&
                 painting.texts.draw(path.Get(),m,brushColor(fill),brushColor(line),line?width:0)))return textPass->back();
        textPass->open();
        textPass->painter=false;
    }
    ComPtr<ID2D1PathGeometry> real;
    if(ours){
        if(FAILED(original::createPath(drawingService()->factory(),&real)) || !glyphOutline.copyTo(real.Get()))return;
        shape=real.Get();
    }
    original::drawOutline(canvas,shape,fill,x,y,line,width,style,transform);
}
bool colorGlyph(Text* text,float x,float y){
    if(textPass && textPass->painter){
        auto font=fontFace(text->ownFont()?reinterpret_cast<BYTE*>(&text->ownFont()):&text->font());
        ComPtr<IDWriteFontFace2> face;
        if(SUCCEEDED(font->QueryInterface(IID_PPV_ARGS(&face))) && !face->IsColorFont())return false;
        textPass->open();
        // Without a color in this font it comes back as an outline. Do not change over for every such letter.
        textPass->painter=original::colorGlyph(text,x,y);
        return textPass->painter;
    }
    return original::colorGlyph(text,x,y);
}
void textImage(Text* text,float x,float y){
    if(textPass && text->image())textPass->open();
    original::textImage(text,x,y);
}
void strikeLine(Text* text){
    if(textPass && text->strike())textPass->open();
    original::strikeLine(text);
}
Setting settings[]{{IDC_TEXTS,L"Texts",{{"texts",&gpuTexts},{"outlines",&directOutlines}},[]{return added;},IDC_DIRECT}};
const Feature feature{.add=add,.settings=settings};
}
namespace patterns {
// The host compiles a std::wregex for every control code such as <s60>, twice per text and frame, and throws
// it away. What it compiles from a constant never changes, so compile each pattern once and hand out what
// copying a std::wregex gives: the same nodes and locale with one more reference. Matching stays the host's.
struct Regex { BYTE* root; void* collate; void* ctype; void* reserved; void** locale; };
static_assert(sizeof(Regex)==0x28);
std::atomic<bool> sharedPatterns{true};
std::span<const uint8_t> rdata;
std::mutex tagLock;
std::unordered_map<const void*,preview::TagPattern> tagPatterns; // by the root of the compiled pattern
Regex* buildRegex(Regex* out,const wchar_t* pattern){
    const auto at=reinterpret_cast<const uint8_t*>(pattern);
    if(!sharedPatterns || at<rdata.data() || at>=rdata.data()+rdata.size())return original::buildRegex(out,pattern); // .rdata only
    static std::mutex lock;
    static std::unordered_map<const wchar_t*,Regex> compiled; // about 30 patterns, kept until the host exits
    std::lock_guard hold(lock);
    auto found=compiled.find(pattern);
    if(found==compiled.end()){
        Regex made{};
        original::buildRegex(&made,pattern);
        preview::TagPattern tag;
        if(tag.load(pattern)){
            std::lock_guard tags(tagLock);
            tagPatterns.emplace(made.root,std::move(tag));
        }
        found=compiled.emplace(pattern,made).first;
    }
    *out=found->second;
    _InterlockedIncrement(reinterpret_cast<long*>(out->root+0x2c));
    static_cast<void(***)(void*)>(static_cast<void*>(out->locale))[0][1](out->locale); // _Incref
    return out;
}
bool install(avihook::Group& group,const nsb::Image& disk){
    rdata=nsb::Image::fromModule(GetModuleHandleW(nullptr))->section(".rdata");
    return add(group,disk);
}
const Feature feature{.add=install};
}
namespace tags {
std::atomic<bool> ownTags{true};
// std::regex_search on those patterns costs the host more than the rest of a control code. Fill in the same
// std::wcmatch ourselves when the pattern is a simple one and matches right where the search starts.
struct SubMatch { const wchar_t* first; const wchar_t* second; uint64_t matched; };
struct MatchResults { const wchar_t* start; uint64_t ready; SubMatch* first; SubMatch* last; SubMatch* end; SubMatch prefix,suffix,null; };
static_assert(sizeof(MatchResults)==sizeof(std::wcmatch) && sizeof(SubMatch)==sizeof(std::wcsub_match));
uint64_t searchTag(const wchar_t* first,const wchar_t* stop,MatchResults* out,const Regex* regex,UINT flags,const wchar_t* before){
    if(ownTags && out && !out->first && !flags && first==before){
        const preview::TagPattern* tag{};
        {
            std::lock_guard hold(tagLock);
            if(const auto found=tagPatterns.find(regex->root);found!=tagPatterns.end())tag=&found->second;
        }
        preview::TagPattern::Range m[preview::TagPattern::groupLimit];
        // std::wregex gives up on very long texts. Leave those to it.
        if(tag && tag->match(first,stop,m) && m[0].last-first<200){
            const auto all=static_cast<SubMatch*>(alloc(tag->groups*sizeof(SubMatch)));
            for(int i=0;i<tag->groups;i++)all[i]=m[i].first?SubMatch{m[i].first,m[i].last,1}:SubMatch{stop,stop,0};
            const auto end=m[0].last;
            *out={first,1,all,all+tag->groups,all+tag->groups,{first,first,0},{end,stop,end!=stop},{stop,stop,0}};
            return 1;
        }
    }
    return original::searchTag(first,stop,out,regex,flags,before);
}
Setting settings[]{{IDC_TAGS,L"Tags",{{"tags",&ownTags},{"patterns",&sharedPatterns}},[]{return patterns::added;}}};
const Feature feature{.add=add,.settings=settings};
}
