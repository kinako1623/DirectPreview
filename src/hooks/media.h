#pragma once
#include "state.h"
#include "media.hooks.h"
namespace movies {
// The host asks for a movie's picture only when it is about to draw it, so every frame waits for the decoder.
// While a movie plays steadily, let the host's own request run once more for the next frame. It works out the
// position and speed itself, so nothing is guessed.
std::atomic<bool> readAhead{true};
struct Cache { BYTE unknown[0x30]; UINT limit; }; // in MiB
struct {
    std::mutex lock;
    std::unordered_map<Movie*,int> shown; // the frame each movie was last asked for
    uint64_t rendering=0,bytes=0;        // the frame being rendered and what its movies take at most
} asked;
uint64_t preloadMovie(Movie* movie,Context* context,uint64_t c,uint64_t d){
    const auto result=original::preloadMovie(movie,context,c,d);
    if(!watching || !readAhead)return result;
    const auto object=context->object();
    const int frame=context->frame();
    const UINT size=movieSize(movie);
    {
        std::lock_guard hold(asked.lock);
        if(asked.rendering!=context->rendering()){asked.rendering=context->rendering();asked.bytes=0;}
        asked.bytes+=uint64_t(size&0xffff)*(size>>16)*8;
        const auto run=asked.shown.try_emplace(movie,frame).first;
        // Skipped frames and a changing speed end the run, so a wrong step costs one extra read at most.
        const bool steady=run->second==frame-1;
        run->second=frame;
        // Two frames of every movie have to stay in the host's picture cache with room for other pictures.
        const uint64_t room=uint64_t(movie->pictures()->cache().limit)<<20;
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
// before. The traded memory holds an older one, so mark it, and bring that picture back if the marks are still there.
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
    if(_ReturnAddress()!=readByPlugin() || !tradeReads)return original::convertPicture(picture,header,data);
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
    if(!row || row!=stride || data!=read.data() || !own.data() || bytes<64 || bytes>own.capacity() || read.capacity()!=own.capacity())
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
    std::mutex lock;
    std::unordered_map<void*,size_t> sizes;     // every live big block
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
    if(p)spares.sizes[p]=size;
    return p;
}
void alignedFree(void* p){
    if(p){
        std::lock_guard hold(spares.lock);
        if(const auto found=spares.sizes.find(p);found!=spares.sizes.end()){
            const auto size=found->second;
            spares.sizes.erase(found);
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
    static std::unordered_set<std::wstring> seen; // only the render thread loads stills
    const auto before=cache->used();
    original::loadStill(cache,out,path,d);
    if(!countOnce)return;
    if(!before)seen.clear();
    if(cache->used()<=before)return;
    if(!seen.insert(*path).second)cache->used()=before;
}
Setting settings[]{{IDC_STILLS,L"CountStills",{{"stills",&countOnce}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings};
}
