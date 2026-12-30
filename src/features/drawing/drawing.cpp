#include "drawing.h"
#include "figures.h"
#include "text.h"
#include "tags.h"
#include "lookup.h"
#include "host.h"
#include "playback.h"
#include "drawing.hooks.h"
#include <dwrite_2.h>
#include <intrin.h>
#include <mutex>
#include <regex>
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
namespace texts {
thread_local preview::GlyphOutline* caught{}; // takes the next path that the host asks for
bool catches(); // whether it can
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
    if(gpuFigures && width>0 && height>0 && !(scale>0 && rounded) && (!stroked || (gpuStrokes && line>0))){
        const float less=stroked?line/scale:0,from=less*.5f+offset;
        thread_local preview::GlyphOutline outline;
        auto& sink=outline.sink;
        sink.clear();
        // The host asks Direct2D for a path and writes the figure to it. Let it write to ours at once.
        ComPtr<ID2D1PathGeometry> path;
        {
            struct Catch { ~Catch(){texts::caught=nullptr;} } ends;
            texts::caught=texts::catches()?&outline:nullptr;
            makePath(shape->path(),&path,from,from,width-less,height-less);
        }
        // One figure. With more of them it would matter which way they go round.
        if(path && (path.Get()==&outline || SUCCEEDED(path->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_CUBICS_AND_LINES,nullptr,&sink))) &&
           sink.valid && sink.figures.size()==1 && !(stroked && sink.open)){
            FigureBuffer* made{};
            const auto allocate=[&]{
                made=newBuffer(w,h,DXGI_FORMAT_R16G16B16A16_FLOAT);
                return made->texture();
            };
            std::lock_guard lock(figureGate);
            if(ours() && painting.figures.paint(dc,sink.curves.data(),sink.curves.size(),stroked?line*.5f:0,w,h,rgba,allocate)){
                ++painting.counts.shaderDraws;
                *out=made;
                return out;
            }
            if(made)dropBuffer(made); // let the host draw it and handle the shortage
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
// picture only if something else comes up. After emoji, images and strikethrough TextPainter goes on. After a letter with
// a sharp or huge outline Direct2D draws the rest.
struct Canvas { ID2D1Bitmap1* bitmap; ID2D1DeviceContext* dc; };
struct Letter { BYTE place[0x30]; std::shared_ptr<void> path; };
static_assert(sizeof(Letter)==0x40);
struct TextPass;
thread_local TextPass* textPass{};
struct TextPass {
    FigureBuffer* out;
    bool& drawn; // set at the end if all of it is in the picture
    Canvas canvas{};
    ComPtr<ID2D1Multithread> guard;
    std::unique_lock<std::mutex> lock{figureGate,std::defer_lock};
    bool begun=false,native=false; // Direct2D has the picture, and is the one that draws
    bool painter=true;             // TextPainter may still draw
    // The same for nearly every letter. Held, so that no other can get the address.
    ComPtr<ID2D1StrokeStyle> style;
    bool round=false;
    ComPtr<IUnknown> plain; // a font without colors
    bool isRound(ID2D1StrokeStyle* s){
        if(!s)return false;
        if(s!=style.Get()){
            style=s;
            round=s->GetLineJoin()==D2D1_LINE_JOIN_ROUND && s->GetDashStyle()==D2D1_DASH_STYLE_SOLID;
        }
        return round;
    }
    bool isPlain(IUnknown* font){
        if(font==plain.Get())return true;
        ComPtr<IDWriteFontFace2> face;
        if(FAILED(font->QueryInterface(IID_PPV_ARGS(&face))) || face->IsColorFont())return false;
        plain=font;
        return true;
    }
    TextPass(FigureBuffer* target,bool& drawn):out(target),drawn(drawn){
        canvas.dc=gpu::service()->canvas();
        const auto factory=drawingService()->factory();
        if(FAILED(factory->QueryInterface(IID_PPV_ARGS(&guard))))return;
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
        if(!guard)return;
        const bool ours=std::exchange(textPass,nullptr)!=nullptr;
        if(!native)painting.texts.flush();
        if(begun)canvas.dc->EndDraw();
        if(canvas.bitmap){canvas.dc->SetTarget(nullptr);canvas.bitmap->Release();}
        drawn=ours && painting.texts.end();
        guard->Leave();
    }
};
void renderText(Text* text,FigureBuffer* out){
    const auto site=_ReturnAddress();
    // All three callers have just cleared the picture: a text, one split into characters and a script.
    if((site!=whole() && site!=split() && site!=byScript()) || !gpuTexts || !ours() || !direct ||
       !out->texture() || !text->length())return original::renderText(text,out);
    bool drawn=false;
    {
        TextPass pass(out,drawn);
        if(textPass){
            layOut(text,&pass.canvas);
            ++painting.counts.texts;
            painting.counts.mixedTexts+=pass.begun;
        }
    }
    if(drawn)return;
    text->letters().clear(); // they come again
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
bool catches(){return directOutlines && added && drawingService() && attach::createPath(drawingService()->factory());}
HRESULT createPath(ID2D1Factory* factory,ID2D1PathGeometry** out){
    if(caught){*out=std::exchange(caught,nullptr);return S_OK;}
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
        if((!line || textPass->isRound(style)) &&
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
        if(textPass->isPlain(fontFace(text->ownFont()?reinterpret_cast<BYTE*>(&text->ownFont()):&text->font())))return false;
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
// The about 30 patterns of the host.
preview::AddressTable<Regex> compiled; // by the text of the pattern
preview::AddressTable<preview::TagPattern> tagPatterns; // by the root of the compiled pattern
Regex* buildRegex(Regex* out,const wchar_t* pattern){
    const auto at=reinterpret_cast<const uint8_t*>(pattern);
    if(!sharedPatterns || at<rdata.data() || at>=rdata.data()+rdata.size())return original::buildRegex(out,pattern); // .rdata only
    auto found=compiled.find(pattern);
    if(!found){
        static std::mutex lock;
        std::lock_guard hold(lock);
        found=compiled.find(pattern);
        if(!found){
            Regex made{};
            original::buildRegex(&made,pattern);
            found=compiled.add(pattern,made);
            if(!found){*out=made;return out;}
            preview::TagPattern tag;
            if(tag.load(pattern))tagPatterns.add(made.root,std::move(tag));
        }
    }
    *out=*found;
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
// std::wcmatch ourselves when the pattern is a simple one and matches right where the search starts, or nowhere.
struct SubMatch { const wchar_t* first; const wchar_t* second; uint64_t matched; };
struct MatchResults { const wchar_t* start; uint64_t ready; SubMatch* first; SubMatch* last; SubMatch* end; SubMatch prefix,suffix,null; };
static_assert(sizeof(MatchResults)==sizeof(std::wcmatch) && sizeof(SubMatch)==sizeof(std::wcsub_match));
uint64_t searchTag(const wchar_t* first,const wchar_t* stop,MatchResults* out,const Regex* regex,UINT flags,const wchar_t* before){
    // Without out the host only asks whether there is one.
    if(ownTags && first==before && (out?!out->first && !flags:flags==std::regex_constants::match_any)){
        const auto tag=tagPatterns.find(regex->root);
        preview::TagPattern::Range m[preview::TagPattern::groupLimit];
        // std::wregex gives up on very long texts. Leave those to it.
        const bool found=tag && tag->match(first,stop,m);
        if(tag && !found && tag->never(first,stop)){
            if(out)out->ready=1; // all that the host changes then
            return 0;
        }
        if(found && m[0].last-first<200){
            if(!out)return 1;
            const auto all=static_cast<SubMatch*>(alloc(tag->groups*sizeof(SubMatch)));
            for(int i=0;i<tag->groups;i++)all[i]=m[i].first?SubMatch{m[i].first,m[i].last,1}:SubMatch{stop,stop,0};
            const auto end=m[0].last;
            *out={first,1,all,all+tag->groups,all+tag->groups,{first,first,0},{end,stop,end!=stop},{stop,stop,0}};
            return 1;
        }
    }
    if(ownTags && regex->root && (!out || !out->first)){
        const auto text=preview::beginning(regex->root);
        if(!text.empty() && std::wstring_view(first,stop).find(text)==std::wstring_view::npos){
            if(out)out->ready=1;
            return 0;
        }
    }
    return original::searchTag(first,stop,out,regex,flags,before);
}
Setting settings[]{{IDC_TAGS,L"Tags",{{"tags",&ownTags},{"patterns",&sharedPatterns}},[]{return patterns::added;}}};
const Feature feature{.add=add,.settings=settings};
}
