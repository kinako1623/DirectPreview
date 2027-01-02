#include "pictures.h"
#include "shaders.h"
#include "textures.h"
#include "lookup.h"
#include "visibility.h"
#include "host.h"
#include "playback.h"
#include "pictures.hooks.h"
#include <d3d11.h>
#include <dxgi1_4.h>
#include <intrin.h>
#include <wrl/client.h>
#include <array>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
using gpu::FigureBuffer;
namespace {
// The pixel check fills what a partial copy leaves out, so that a read from there shows.
void markUnset([[maybe_unused]] FigureBuffer* b){
#ifdef PREVIEW_PIXEL_CHECK
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
    const FLOAT magenta[4]{1,0,1,1};
    hostContext()->GetDevice(&device);
    if(SUCCEEDED(device->CreateRenderTargetView(b->texture(),nullptr,&view)))hostContext()->ClearRenderTargetView(view.Get(),magenta);
#endif
}
// An option of the host. Its dialog writes it and its other threads read it without a lock, so there is none to wait for. On x64
// each of these is one aligned move. The plugin never writes them.
template<class T>T option(T& value){return std::atomic_ref(value).load(std::memory_order_relaxed);}
}
namespace blending {
// For a blend mode the host copies the whole frame before each draw, and its shaders read from that copy only the
// pixel they are about to write. Copy the part the picture lands on.
std::atomic<bool> copyParts{true};
struct Landing { const float* matrix; const FigureBuffer* picture; };
thread_local Landing current{};
uint64_t drawObject(Effect* effect,Context* context,BYTE* target,FigureBuffer* picture){
    struct Restore { Landing prev; ~Restore(){current=prev;} } restore{current};
    // The host fills in the matrix before it copies the frame. Other shapes than a plain rectangle stay with the host.
    current={&effect->values()->matrix(),context->shape()?nullptr:picture};
    return original::drawObject(effect,context,target,picture);
}
FigureBuffer** copyFrame(Target* target,FigureBuffer** out,uint64_t asIs,double d){
    preview::Area area;
    const UINT w=target->w(),h=target->h();
    if(_ReturnAddress()!=copiesFrame() || !copyParts || !current.picture || !(asIs&0xff) || target->samples()!=1 ||
       !preview::landing(current.matrix,current.picture->w(),current.picture->h(),w,h,area))return original::copyFrame(target,out,asIs,d);
    *out=newBuffer(w,h,static_cast<Service*>(target->service())->format());
    markUnset(*out);
    if(area.left<area.right && area.top<area.bottom){
        const D3D11_BOX box{area.left,area.top,0,area.right,area.bottom,1};
        hostContext()->CopySubresourceRegion((*out)->texture(),0,area.left,area.top,0,target->texture(),0,&box);
    }
    return out;
}
Setting settings[]{{IDC_PARTS,L"BlendParts",{{"parts",&copyParts}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings};
}
namespace buffers {
// Every still picture object gets a copy of the cached picture in full size. Share the cached one instead. The host
// writes through a target or access view, a Direct2D surface or copyRegion, and hands textures out to filter
// plugins. Each of them goes through ownCopy first.
std::atomic<bool> shareStills{true};
preview::Shares shares;
void ownCopy(FigureBuffer* b){
    if(!b || !b->texture() || !shares.has(b->texture()))return;
    struct { ID3D11Texture2D* texture; D3D11_TEXTURE2D_DESC desc; } made{nullptr,b->desc()}; // a Held
    const auto desc=b->desc();
    makeTexture(reinterpret_cast<Held*>(&made),&desc,nullptr,0);
    const auto old=std::exchange(b->texture(),made.texture);
    if(b->resource())std::exchange(b->resource(),nullptr)->Release();
    hostContext()->CopyResource(b->texture(),old);
    shares.leave(old);
    old->Release();
}
// Another buffer with the same texture. The host makes the views for writing again when it needs them.
FigureBuffer* another(const FigureBuffer* of){
    const auto made=static_cast<FigureBuffer*>(gpu::alloc(bufferSize));
    memcpy(made,of,bufferSize);
    made->target()=nullptr;made->access()=nullptr;
    if(made->resource())made->resource()->AddRef();
    shares.add(made->texture());
    return made;
}
bool isTarget(ID3D11Resource* r){
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    Microsoft::WRL::ComPtr<ID3D11Resource> drawn;
    hostContext()->OMGetRenderTargets(1,&target,nullptr);
    if(target)target->GetResource(&drawn);
    return drawn.Get()==r;
}
// The host may have just drawn it. A texture cannot be read while it is still the target.
void readable(ID3D11Resource* r){if(isTarget(r))hostContext()->OMSetRenderTargets(0,nullptr,nullptr);}
// The picture of a nested scene, which every object that shows the scene would copy. See scene.cpp.
bool share(ID3D11Texture2D* t){
    if(!sizes::added || !shareStills)return false;
    readable(t);
    shares.add(t);
    return true;
}
bool leave(ID3D11Texture2D* t){return shares.leave(t);}
}
namespace lending {
// In two places the host makes a buffer and at once fills it with CopyResource, on the context that it finds through
// that buffer. Such a buffer comes with a context of ours that takes this one call instead.
std::atomic<bool> lendCopies{true};
struct Filling { FigureBuffer* buffer; void* service; preview::Area part; bool share; };
thread_local Filling filling{};
void STDMETHODCALLTYPE fill(void*,ID3D11Resource*,ID3D11Resource* from){
    const auto f=std::exchange(filling,{});
    const auto context=hostContext();
    f.buffer->service()=f.service;
    if(!f.share){
        const auto& a=f.part;
        const D3D11_BOX box{a.left,a.top,0,a.right,a.bottom,1};
        if(a.left<a.right && a.top<a.bottom)context->CopySubresourceRegion(f.buffer->texture(),0,a.left,a.top,0,from,0,&box);
        return;
    }
    readable(from);
    f.buffer->texture()=static_cast<ID3D11Texture2D*>(from);
    f.buffer->texture()->GetDesc(&f.buffer->desc());
    shares.add(f.buffer->texture());
}
void takeCopy(FigureBuffer* buffer,bool share,preview::Area part={}){
    static const auto table=[]{std::array<void*,48> t{};t[47]=reinterpret_cast<void*>(&fill);return t;}(); // CopyResource
    static const struct { void* const* table; } context{table.data()};
    static const auto service=[]{
        std::array<const void*,0x200> s{};
        s[Service::Members::at<0x110>()/sizeof(void*)]=&context;
        return s;
    }();
    filling={buffer,std::exchange(buffer->service(),const_cast<void*>(static_cast<const void*>(service.data()))),part,share};
}
// Splitting a picture into objects copies it for each of them.
FigureBuffer* makeBuffer(FigureBuffer* at,UINT w,UINT h,double d){
    if(_ReturnAddress()!=splitsPicture() || !shareStills || !lendCopies)return original::makeBuffer(at,w,h,d);
    const auto made=original::makeBuffer(at,0,0,d); // without a texture
    made->w()=w;made->h()=h;
    takeCopy(made,true);
    return made;
}
// The same as blending::drawObject(), into a buffer.
uint64_t drawInto(Effect* effect,void* how,FigureBuffer* target,FigureBuffer* picture,void* shape){
    struct Restore { Landing prev; ~Restore(){current=prev;} } restore{current};
    current={&effect->values()->matrix(),shape?nullptr:picture};
    return original::drawInto(effect,how,target,picture,shape);
}
Setting settings[]{{IDC_LEND,L"ShareParts",{{"lend",&lendCopies}},[]{return added;},IDC_SHARES}};
const Feature feature{.add=add,.settings=settings};
}
namespace buffers {
FigureBuffer** cloneBuffer(FigureBuffer* from,FigureBuffer** out,double d){
    const auto site=_ReturnAddress();
    BENCH(
        struct Site { ~Site(){preview::asker=nullptr;} } done;
        preview::asker=site;
    )
    // A script that draws with a blend mode copies its target here and at once a second time in the same way.
    if(site==clonedTarget() && blending::copyParts){
        preview::Area part;
        *out=newBuffer(from->w(),from->h(),from->format());
        markUnset(*out);
        const auto& now=blending::current;
        if(lending::lendCopies && now.picture && preview::landing(now.matrix,now.picture->w(),now.picture->h(),from->w(),from->h(),part))lending::takeCopy(*out,false,part);
        return out;
    }
    if(site!=clonedStill() || !shareStills || !from->texture())return original::cloneBuffer(from,out,d);
    if(!from->resource())makeView(from,nullptr,nullptr,nullptr);
    *out=another(from);
    return out;
}
}
namespace sizes { // without the known size the pictures are not shared
Setting settings[]{{IDC_SHARES,L"SharePictures",{{"shares",&shareStills}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings};
}
namespace buffers {
std::atomic<bool> keepViews{true},keepRoom{true},roomy{false}; // roomy: while the host plays or saves
uint64_t usualLimit(){return uint64_t(std::max(option(kept()->limit()),0))<<20;} // what the user has set in the host
// The host reads and writes these only under the lock of the store, and so do we. Another thread can change them right after, so
// this is a hint: what changes the store looks again under the lock.
struct Filled { uint64_t used,limit; };
Filled filled(){
    auto& store=kept()->store();
    if(lock(&store))return {};
    const Filled now{store.used(),store.limit()};
    unlock(&store);
    return now;
}
// Gives back what a heavier part of the playback has needed, but never less than the usual limit.
void narrow(uint64_t need){
    auto& store=kept()->store();
    if(lock(&store))return;
    const auto before=store.used();
    if(const auto limit=std::max(need,usualLimit());roomy && limit<store.limit()){store.limit()=limit;evict(&store);} // see createTexture()
    const auto gone=before-store.used();
    unlock(&store);
    if(gone && preview::views.on)preview::views.released(gone);
}
uint64_t releaseTexture(Held* at,void* b,double c,double d){
    if(!at->texture())return original::releaseTexture(at,b,c,d);
    if(shares.leave(at->texture()))return std::exchange(at->texture(),nullptr)->Release();
    if(!preview::views.on && !roomy)return original::releaseTexture(at,b,c,d);
    // What the host's store of released textures does not take or drops for it is gone.
    const auto desc=at->desc();
    const auto texture=at->texture();
    const auto before=filled();
    const auto with=before.used+preview::Room::bytes(desc);
    const auto result=original::releaseTexture(at,b,c,d);
    const auto gone=with>before.limit || !usualLimit()?int64_t(with-filled().used):0; // with no limit set it keeps nothing
    if(gone>0 && preview::views.on)preview::views.released(gone);
    if(roomy){
        const auto now=GetTickCount64();
        preview::room.released(desc,gone>0,now);
        if(before.limit>usualLimit())if(const auto need=preview::room.needed(texture,desc,now))narrow(*need);
    }
    return result;
}
std::atomic<uint64_t>& chosenRoom(){static std::atomic<uint64_t> bytes=readLimit(L"TextureLimitMB").value_or(0);return bytes;}
uint64_t roomLimit(){return chosenRoom();}
bool saveRoomLimit(unsigned mib){
    chosenRoom()=uint64_t(mib)<<20;
    return writeLimit(L"TextureLimitMB",mib?std::optional(mib):std::nullopt);
}
// Up to what the user has set, or a part of the video memory that Windows grants the process. The setting of the host itself
// stays as it is.
uint64_t mostRoom(ID3D11DeviceContext* context){
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIAdapter3> memory;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    context->GetDevice(&device);
    if(FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter.As(&memory)) ||
       FAILED(memory->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)))return 0;
    const auto chosen=roomLimit();
    return chosen?std::min(chosen,info.Budget):info.Budget/2;
}
// Back to the host's own limit. It would drop what is over it only with the next texture that it releases.
void usualRoom(){
    preview::room.clear();
    if(!added || !kept())return;
    auto& store=kept()->store();
    if(lock(&store))return;
    store.limit()=usualLimit();
    evict(&store);
    unlock(&store);
}
std::mutex turns; // the render thread may find the end of a playback while the next one begins on the thread for events
void settle(){
    std::lock_guard hold(turns);
    if(!roomy || editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT)return;
    roomy=false;
    usualRoom();
    preview::views.on=false;
    preview::views.clear();
}
void createTexture(Held* at,const D3D11_TEXTURE2D_DESC* wanted,const void* data,double d){
    // What a playback has kept leaves the memory only with the next commands to the GPU. The host draws the picture that stands
    // still, on this thread, before it tells of the end, and often nothing after that.
    if(roomy && editor && editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_EDIT)settle();
    const auto desc=*wanted;
    const bool tight=roomy && preview::room.recent(GetTickCount64()); // else there is room for all of them
    const auto before=tight?filled().used:0;
    original::createTexture(at,wanted,data,d);
    if(!tight || filled().used<before)return; // one was there
    const auto more=preview::room.missed(desc,GetTickCount64());
    if(!more)return;
    const auto most=preview::room.most([]{return mostRoom(hostContext());},GetTickCount64());
    auto& store=kept()->store();
    if(lock(&store))return;
    if(roomy && store.limit() && store.limit()+more<=most)store.limit()+=more; // or usualRoom() has been here in between
    unlock(&store);
}
void resourceView(FigureBuffer* b,void* x,void* y,void* z){
    preview::views.get(b->texture(),&b->resource(),[&](auto){original::resourceView(b,x,y,z);});
}
void targetView(FigureBuffer* b,void* x,void* y,void* z){
    ownCopy(b);
    preview::views.get(b->texture(),&b->target(),[&](auto){original::targetView(b,x,y,z);});
}
void accessView(FigureBuffer* b,void* x,void* y,void* z){
    ownCopy(b);
    preview::views.get(b->texture(),&b->access(),[&](auto){original::accessView(b,x,y,z);});
}
void* getSurface(void* out,FigureBuffer* b,double d){ownCopy(b);return original::getSurface(out,b,d);}
void copyRegion(FigureBuffer* to,FigureBuffer* from,int x,int y,int w,int h){ownCopy(to);original::copyRegion(to,from,x,y,w,h);}
// Just before a filter plugin gets its picture.
void describeInput(void* effect,void* context,void* a,void* b,FigureBuffer* picture){ownCopy(picture);original::describeInput(effect,context,a,b,picture);}
FigureBuffer* sourcePicture(void* name,uint64_t a,uint64_t b){const auto p=original::sourcePicture(name,a,b);ownCopy(p);return p;}
FigureBuffer* resultPicture(void* name,uint64_t a,uint64_t b){const auto p=original::resultPicture(name,a,b);ownCopy(p);return p;}
Setting settings[]{
    {IDC_VIEWS,L"ReuseViews",{{"views",&keepViews}},[]{return added;}},
    {IDC_ROOM,L"TextureCache",{{"room",&keepRoom}},[]{return added;}},
};
void turn(bool playing,bool editing){
    std::lock_guard hold(turns);
    preview::views.on=playing && keepViews && added;
    roomy=keepRoom && added && !editing;
    if(!roomy)usualRoom();
    if(!playing)preview::views.clear();
}
const Feature feature{.add=add,.settings=settings,.turn=turn};
}
namespace shaders {
// A script's shader may read the picture that it draws to. The host has the target set by then and copies the whole
// picture for reading. When the shader is going to replace every pixel, read the picture itself and draw to a new one.
std::atomic<bool> tradeSources{true};
struct ScriptDraw { bool replaces; const void* shader; FigureBuffer* target; FigureBuffer* source; };
thread_local ScriptDraw scriptDraw{};
std::shared_mutex shaderLock; // faster than std::mutex
preview::ByAddress<const void*,bool> fullShaders; // by the host's shader object, set again whenever it is loaded
void loadShader(void* shader,const void* code,size_t size){
    original::loadShader(shader,code,size);
    std::lock_guard hold(shaderLock);
    fullShaders[shader]=preview::writesAll(code,size);
}
void* findShader(const char* name){return const_cast<void*>(scriptDraw.shader=original::findShader(name));}
int scriptShader(void* lua){ // obj.pixelshader(name,target,resources,constants,blend,sampler)
    struct Restore { ScriptDraw prev; ~Restore(){scriptDraw=prev;} } restore{scriptDraw};
    const int count=api()->count()(lua);
    const auto blend=count<5?"copy":api()->toString()(lua,5,nullptr);
    scriptDraw={blend && !strcmp(blend,"copy")};
    return original::scriptShader(lua);
}
ID3D11ShaderResourceView* sourceView(ShaderBuffer* self,void* x,void* y,double d){
    const auto usual=[&]{return original::sourceView(self,x,y,d);};
    const auto target=self->buffer();
    auto& draw=scriptDraw;
    if(!tradeSources || !draw.replaces || self->copy() || !target || !target->texture())return usual();
    FigureBuffer* made;
    if(draw.target==target)made=another(draw.source); // named once more
    else{
        {
            std::lock_guard hold(shaderLock);
            const auto found=fullShaders.find(draw.shader);
            if(found==fullShaders.end() || !found->second)return usual();
        }
        if(!isTarget(target->texture()) || shares.has(target->texture()))return usual();
        made=newBuffer(target->w(),target->h(),target->format());
        if(memcmp(&made->desc(),&target->desc(),sizeof(D3D11_TEXTURE2D_DESC)))hostContext()->CopyResource(made->texture(),target->texture());
        else{
            std::swap(made->texture(),target->texture());
            std::swap(made->target(),target->target());
            std::swap(made->resource(),target->resource());
            std::swap(made->access(),target->access());
            markUnset(target);
            setTarget(target->service(),target,nullptr,nullptr);
            draw.target=target;draw.source=made;
        }
    }
    self->copy()=made;
    if(!made->resource())makeView(made,nullptr,nullptr,nullptr);
    return made->resource();
}
Setting settings[]{{IDC_SOURCES,L"ShaderSources",{{"sources",&tradeSources}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings};
}
namespace movies {
// The host asks for a movie's picture only when it is about to draw it, so every frame waits for the decoder.
// While a movie plays steadily, let the host's own request run once more for the next frame. It works out the
// position and speed itself, so nothing is guessed.
std::atomic<bool> readAhead{true};
struct Cache { BYTE unknown[0x30]; UINT limit; }; // in MiB
struct {
    std::shared_mutex lock;
    preview::ByAddress<Movie*,int> shown; // the frame each movie was last asked for
    uint64_t rendering=0,bytes=0;        // the frame being rendered and what its movies take at most
} asked;
uint64_t preloadMovie(Movie* movie,Context* context,uint64_t c,uint64_t d){
    const auto result=original::preloadMovie(movie,context,c,d);
    if(!watching || !readAhead)return result;
    const auto object=static_cast<MovieObject*>(context->object());
    const int frame=context->frame();
    const UINT size=movieSize(movie);
    {
        std::lock_guard hold(asked.lock);
        if(!watching)return result;
        if(asked.rendering!=context->rendering()){asked.rendering=context->rendering();asked.bytes=0;}
        asked.bytes+=uint64_t(size&0xffff)*(size>>16)*8;
        const auto run=asked.shown.try_emplace(movie,frame).first;
        // Skipped frames and a changing speed end the run, so a wrong step costs one extra read at most.
        const bool steady=run->second==frame-1;
        run->second=frame;
        // Two frames of every movie have to stay in the host's picture cache with room for other pictures.
        const uint64_t room=uint64_t(option(movie->pictures()->cache().limit))<<20;
        if(!steady || !object || frame>=object->last() || asked.bytes*3>room)return result;
    }
    BYTE section[0x20];
    memcpy(section,&context->section(),sizeof section);
    const double time=context->time();
    const auto place=[&](int f,double t){context->frame()=f;context->time()=t;};
    place(frame+1,time+1);
    makeSection(&context->section(),object,frame+1,time+1);
    original::preloadMovie(movie,context,c,d);
    place(frame,time);
    memcpy(&context->section(),section,sizeof section);
    return result;
}
Setting settings[]{{IDC_AHEAD,L"ReadAhead",{{"ahead",&readAhead}},[]{return added;}}};
void turn(bool playing,bool){if(!playing){std::lock_guard hold(asked.lock);asked.shown.clear();}}
const Feature feature{.add=add,.settings=settings,.turn=turn};
}
namespace reads {
// An input plugin writes every picture of every movie into one buffer, and the host copies it from there to memory of
// its own. Where the rows are the same, let the two trade their memory instead.
std::atomic<bool> tradeReads{true};
// When a movie has no picture to give, its plugin leaves the buffer as it is and the host shows the picture read
// before. The traded memory holds an older one, so mark it, and bring that picture back if the marks are still there. Not if a
// smaller picture has come in between: the host shows what is left of both then, and we something older behind the small one.
struct LastRead {
    std::mutex lock;
    std::shared_ptr<void> picture;
    static constexpr BYTE mark[16]{0x50,0x44,0xa7,0x1e,0x93,0x5b,0xc8,0x02,0xf1,0x6d,0x3a,0xb4,0x0f,0xe9,0x76,0x85};
    static std::array<size_t,3> places(size_t bytes){return {0,bytes/2&~size_t(15),bytes-sizeof mark};}
    static void set(void* data,size_t bytes){for(auto at:places(bytes))memcpy(static_cast<BYTE*>(data)+at,mark,sizeof mark);}
    static bool untouched(const void* data,size_t bytes){
        if(bytes<sizeof mark)return false;
        const auto all=places(bytes);
        return std::all_of(all.begin(),all.end(),[&](size_t at){return !memcmp(static_cast<const BYTE*>(data)+at,mark,sizeof mark);});
    }
} lastRead;
void convertPicture(Picture* picture,BITMAPINFOHEADER* header,void* data){
    if(_ReturnAddress()!=readByPlugin())return original::convertPicture(picture,header,data);
    auto& read=*reinterpret_cast<Memory*>(reinterpret_cast<BYTE*>(header)-Reading::Members::at<0x10>());
    auto& own=*reinterpret_cast<Memory*>(&picture->data());
    const UINT height=picture->h(),stride=picture->stride(),format=picture->format();
    const UINT width=header->biWidth,bits=header->biBitCount;
    const UINT row=bits==16 && format==DXGI_FORMAT_YUY2?(width*2+3)&~3u:
        bits==64 && (format==DXGI_FORMAT_R16G16B16A16_FLOAT || format==DXGI_FORMAT_R16G16B16A16_UNORM)?width*8:0;
    const size_t bytes=size_t(row)*height;
    std::lock_guard hold(lastRead.lock);
    if(lastRead.picture && data==read.data() && LastRead::untouched(data,read.used())){
        const auto& before=*reinterpret_cast<const Memory*>(&static_cast<Picture*>(lastRead.picture.get())->data());
        memcpy(data,before.data(),std::min(before.used(),read.used()));
    }
    // A small picture must not end up with the memory of a big one: the host counts only what it uses.
    if(!tradeReads || !row || row!=stride || data!=read.data() || !own.data() || bytes<64 || bytes>own.capacity() || read.capacity()!=own.capacity())
        return original::convertPicture(picture,header,data);
    std::swap(read.data(),own.data());
    LastRead::set(read.data(),read.used());
    // The host made the picture with make_shared, so its counts are just before it.
    struct { void* picture; void* counts; } shared{picture,reinterpret_cast<BYTE*>(picture)-0x10};
    lastRead.picture=reinterpret_cast<const std::shared_ptr<void>&>(shared);
}
Setting settings[]{{IDC_READS,L"MovieReads",{{"reads",&tradeReads}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings,.closed=[]{std::lock_guard hold(lastRead.lock);lastRead.picture.reset();}};
}
namespace blocks {
// Every decoded picture gets memory of its own. Blocks this big come straight from Windows, which has to
// clear and map each page again. While playing, keep a few freed blocks and hand them out at the same size.
std::atomic<bool> reuseBlocks{true};
struct Blocks {
    static constexpr size_t least=1<<20,most=128<<20;
    std::shared_mutex lock;
    preview::ByAddress<void*,size_t> sizes;     // every live big block
    preview::Hint big;                          // which are the same
    std::vector<std::pair<size_t,void*>> spare; // oldest first
    size_t held=0;
    void clear(size_t limit=0){
        while(held>limit){held-=spare.front().first;original::alignedFree(spare.front().second);spare.erase(spare.begin());}
    }
} spares;
void* alignedAlloc(size_t size,size_t align){
    if(size<spares.least || align!=32)return original::alignedAlloc(size,align);
    std::unique_lock hold(spares.lock);
    void* p{};
    const auto found=std::find_if(spares.spare.begin(),spares.spare.end(),[&](auto& b){return b.first==size;});
    if(found!=spares.spare.end()){p=found->second;spares.held-=size;spares.spare.erase(found);}
    else{hold.unlock();p=original::alignedAlloc(size,align);hold.lock();}
    if(p){spares.sizes[p]=size;spares.big.add(p);}
    return p;
}
void alignedFree(void* p){
    if(p && spares.big.may(p)){
        std::lock_guard hold(spares.lock);
        if(const auto found=spares.sizes.find(p);found!=spares.sizes.end()){
            const auto size=found->second;
            spares.sizes.erase(found);
            spares.big.remove(p);
            if(watching && reuseBlocks && size<=spares.most){
                spares.spare.push_back({size,p});spares.held+=size;
                spares.clear(spares.most);
                return;
            }
        }
    }
    original::alignedFree(p);
}
Setting settings[]{{IDC_BLOCKS,L"ReuseMemory",{{"blocks",&reuseBlocks}},[]{return added;}}};
void turn(bool playing,bool){if(!playing){std::lock_guard hold(spares.lock);spares.clear();}}
const Feature feature{.add=add,.settings=settings,.turn=turn};
}
namespace stills {
// The host stops keeping still pictures on the GPU once a frame uses 256 MB of them, but it counts a picture
// again each time it is used. Count every file once per frame. The host starts a frame at zero.
std::atomic<bool> countOnce{true};
void loadStill(Stills* cache,void* out,const std::wstring* path,double d){
    // Only the render thread loads stills. By the hash of the path, the frame in which it was loaded last.
    static std::unordered_map<uint64_t,uint64_t,decltype([](uint64_t hash){return size_t(hash>>32);})> seen;
    static uint64_t frame=1; // a path that is new comes with 0
    const auto before=cache->used();
    original::loadStill(cache,out,path,d);
    if(!countOnce)return;
    if(!before)frame++;
    if(cache->used()<=before)return;
    if(seen.size()>=4096)seen.clear();
    if(std::exchange(seen[preview::hashOf(*path)],frame)==frame)cache->used()=before;
}
Setting settings[]{{IDC_STILLS,L"CountStills",{{"stills",&countOnce}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings};
}
