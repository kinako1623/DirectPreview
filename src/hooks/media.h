#pragma once
#include "state.h"
namespace {
// The host asks for a movie's picture only when it is about to draw it, so every frame waits for the decoder.
// While a movie plays steadily, let the host's own request run once more for the next frame. It works out the
// position and speed itself, so nothing is guessed.
using PreloadMovie=uint64_t(*)(BYTE*,BYTE*,uint64_t,uint64_t);
PreloadMovie preloadOriginal{};
std::atomic<bool> readAhead{true};
struct {
    std::mutex lock;
    std::unordered_map<BYTE*,int> shown; // the frame each movie was last asked for
    uint64_t rendering=0,bytes=0;        // the frame being rendered and what its movies take at most
} movies;
uint64_t preloadMovie(BYTE* movie,BYTE* context,uint64_t c,uint64_t d){
    const auto result=preloadOriginal(movie,context,c,d);
    if(!watching || !readAhead)return result;
    const auto object=field<BYTE*>(context,0x40);
    const int frame=field<int>(context,0xc);
    const UINT size=reinterpret_cast<UINT(*)(BYTE*)>(host::at<0x1b9930>())(movie);
    {
        std::lock_guard hold(movies.lock);
        if(movies.rendering!=field<uint64_t>(context,0x30)){movies.rendering=field<uint64_t>(context,0x30);movies.bytes=0;}
        movies.bytes+=uint64_t(size&0xffff)*(size>>16)*8;
        const auto run=movies.shown.try_emplace(movie,frame).first;
        // Skipped frames and a changing speed end the run, so a wrong step costs one extra read at most.
        const bool steady=run->second==frame-1;
        run->second=frame;
        // Two frames of every movie have to stay in the host's picture cache with room for other pictures.
        const uint64_t room=uint64_t(field<UINT>(field<BYTE*>(movie,0xc0),0x228))<<20;
        if(!steady || !object || frame>=field<int>(object,0x54) || movies.bytes*3>room)return result;
    }
    BYTE section[0x20];
    memcpy(section,context+0x50,sizeof section);
    const double time=field<double>(context,0x10);
    const auto place=[&](int f,double t){memcpy(context+0xc,&f,sizeof f);memcpy(context+0x10,&t,sizeof t);};
    place(frame+1,time+1);
    reinterpret_cast<void(*)(BYTE*,BYTE*,int,double)>(host::at<0x2913b0>())(context+0x50,object,frame+1,time+1);
    preloadOriginal(movie,context,c,d);
    place(frame,time);
    memcpy(context+0x50,section,sizeof section);
    return result;
}
// An input plugin writes every picture of every movie into one buffer, and the host copies it from there to memory of
// its own. Where the rows are the same, let the two trade their memory instead.
std::atomic<bool> tradeReads{true};
struct Memory { void* data; UINT capacity,used; };
// When a movie has no picture to give, its plugin leaves the buffer as it is and the host shows the picture read
// before. The traded memory holds an older one, so mark it, and bring that picture back if the marks are still there.
struct LastRead {
    std::mutex lock;
    std::shared_ptr<void> picture;
    static constexpr BYTE mark[16]{0x50,0x44,0xa7,0x1e,0x93,0x5b,0xc8,0x02,0xf1,0x6d,0x3a,0xb4,0x0f,0xe9,0x76,0x85};
    static std::array<size_t,3> places(size_t bytes){return {0,bytes/2&~size_t(15),bytes-sizeof mark};}
    static void set(void* data,size_t bytes){for(auto at:places(bytes))memcpy(static_cast<BYTE*>(data)+at,mark,sizeof mark);}
    static bool untouched(const void* data,size_t bytes){
        const auto all=places(bytes);
        return std::all_of(all.begin(),all.end(),[&](size_t at){return !memcmp(static_cast<const BYTE*>(data)+at,mark,sizeof mark);});
    }
} lastRead;
using ConvertPicture=void(*)(BYTE*,BYTE*,void*);
ConvertPicture convertOriginal{};
void convertPicture(BYTE* picture,BYTE* header,void* data){
    if(_ReturnAddress()!=host::at<0x24b74c>() || !tradeReads)return convertOriginal(picture,header,data);
    auto& read=*reinterpret_cast<Memory*>(header-0x10);
    auto& own=*reinterpret_cast<Memory*>(picture+0x10);
    const UINT height=field<UINT>(picture,4),stride=field<UINT>(picture,8),format=field<UINT>(picture,0xc);
    const UINT width=field<UINT>(header,4),bits=field<USHORT>(header,0xe);
    const UINT row=bits==16 && format==DXGI_FORMAT_YUY2?(width*2+3)&~3u:
        bits==64 && (format==DXGI_FORMAT_R16G16B16A16_FLOAT || format==DXGI_FORMAT_R16G16B16A16_UNORM)?width*8:0;
    const size_t bytes=size_t(row)*height;
    std::lock_guard hold(lastRead.lock);
    if(lastRead.picture && data==read.data && LastRead::untouched(data,read.used)){
        const auto& before=*reinterpret_cast<const Memory*>(static_cast<BYTE*>(lastRead.picture.get())+0x10);
        memcpy(data,before.data,std::min(before.used,read.used));
    }
    if(!row || row!=stride || data!=read.data || !own.data || bytes<64 || bytes>std::min(read.capacity,own.capacity))
        return convertOriginal(picture,header,data);
    std::swap(read.data,own.data);
    std::swap(read.capacity,own.capacity);
    LastRead::set(read.data,read.used);
    // The host made the picture with make_shared, so its counts are just before it.
    struct { void* picture; void* counts; } shared{picture,picture-0x10};
    lastRead.picture=reinterpret_cast<const std::shared_ptr<void>&>(shared);
}
// Every decoded picture gets memory of its own. Blocks this big come straight from Windows, which has to
// clear and map each page again. While playing, keep a few freed blocks and hand them out at the same size.
using AlignedAlloc=void*(*)(size_t,size_t);
using AlignedFree=void(*)(void*);
AlignedAlloc allocOriginal{};
AlignedFree freeOriginal{};
std::atomic<bool> reuseBlocks{true};
struct Blocks {
    static constexpr size_t least=1<<20,most=128<<20;
    std::mutex lock;
    std::unordered_map<void*,size_t> sizes;     // every live big block
    std::vector<std::pair<size_t,void*>> spare; // oldest first
    size_t held=0;
    void clear(size_t limit=0){
        while(held>limit){held-=spare.front().first;freeOriginal(spare.front().second);spare.erase(spare.begin());}
    }
} blocks;
void* alignedAlloc(size_t size,size_t align){
    if(size<blocks.least || align!=32)return allocOriginal(size,align);
    std::unique_lock hold(blocks.lock);
    void* p{};
    const auto found=std::find_if(blocks.spare.begin(),blocks.spare.end(),[&](auto& b){return b.first==size;});
    if(found!=blocks.spare.end()){p=found->second;blocks.held-=size;blocks.spare.erase(found);}
    else{hold.unlock();p=allocOriginal(size,align);hold.lock();}
    if(p)blocks.sizes[p]=size;
    return p;
}
void alignedFree(void* p){
    if(p){
        std::lock_guard hold(blocks.lock);
        if(const auto found=blocks.sizes.find(p);found!=blocks.sizes.end()){
            const auto size=found->second;
            blocks.sizes.erase(found);
            if(watching && reuseBlocks && size<=blocks.most){
                blocks.spare.push_back({size,p});blocks.held+=size;
                blocks.clear(blocks.most);
                return;
            }
        }
    }
    freeOriginal(p);
}
// The host stops keeping still pictures on the GPU once a frame uses 256 MB of them, but it counts a picture
// again each time it is used. Count every file once per frame. The host starts a frame at zero.
using LoadStill=void(*)(BYTE*,void*,const std::wstring*,double);
LoadStill stillOriginal{};
std::atomic<bool> countOnce{true};
void loadStill(BYTE* cache,void* out,const std::wstring* path,double d){
    static std::unordered_set<std::wstring> seen; // only the render thread loads stills
    const auto before=field<int64_t>(cache,0x110);
    stillOriginal(cache,out,path,d);
    if(!countOnce)return;
    if(!before)seen.clear();
    if(field<int64_t>(cache,0x110)<=before)return;
    if(!seen.insert(*path).second)memcpy(cache+0x110,&before,sizeof before);
}
}
