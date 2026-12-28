#pragma once
#include "state.h"
#include "visibility.h"
#include "gpu_image.h"
#include "copies.hooks.h"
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
}
namespace drawing {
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
// The host may have just drawn it. A texture cannot be read while it is still the target.
void readable(ID3D11Resource* r){
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    Microsoft::WRL::ComPtr<ID3D11Resource> drawn;
    hostContext()->OMGetRenderTargets(1,&target,nullptr);
    if(target)target->GetResource(&drawn);
    if(drawn.Get()==r)hostContext()->OMSetRenderTargets(0,nullptr,nullptr);
}
// The picture of a nested scene, which every object that shows the scene would copy. See scene_hooks.cpp.
bool shareScene(ID3D11Texture2D* t){
    if(!shareStills)return false;
    readable(t);
    shares.add(t);
    return true;
}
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
// The same as drawing::drawObject(), into a buffer.
uint64_t drawInto(Effect* effect,void* how,FigureBuffer* target,FigureBuffer* picture,void* shape){
    struct Restore { Landing prev; ~Restore(){current=prev;} } restore{current};
    current={&effect->values()->matrix(),shape?nullptr:picture};
    return original::drawInto(effect,how,target,picture,shape);
}
Setting settings[]{{IDC_LEND,L"ShareParts",{{"lend",&lendCopies}},[]{return added;},IDC_SHARES}};
const Feature feature{.add=add,.settings=settings};
}
namespace buffers {
thread_local const void* cloneSite{};
const void* cloning(){return cloneSite;}
FigureBuffer** cloneBuffer(FigureBuffer* from,FigureBuffer** out,double d){
    const auto site=_ReturnAddress();
    struct Site { ~Site(){cloneSite=nullptr;} } done;
    cloneSite=site;
    // A script that draws with a blend mode copies its target here and at once a second time in the same way.
    if(site==clonedTarget() && drawing::copyParts){
        preview::Area part;
        *out=newBuffer(from->w(),from->h(),from->format());
        markUnset(*out);
        const auto& now=drawing::current;
        if(lending::lendCopies && now.picture && preview::landing(now.matrix,now.picture->w(),now.picture->h(),from->w(),from->h(),part))lending::takeCopy(*out,false,part);
        return out;
    }
    if(site!=clonedStill() || !shareStills || !from->texture())return original::cloneBuffer(from,out,d);
    if(!from->resource())makeView(from,nullptr,nullptr,nullptr);
    const auto made=static_cast<FigureBuffer*>(gpu::alloc(bufferSize));
    memcpy(made,from,bufferSize);
    made->target()=nullptr;made->access()=nullptr;
    if(made->resource())made->resource()->AddRef();
    shares.add(made->texture());
    *out=made;
    return out;
}
}
namespace sizes { // without the known size the pictures are not shared
Setting settings[]{{IDC_SHARES,L"SharePictures",{{"shares",&shareStills}},[]{return added;}}};
void enabled(){if(added)nsb::sharing={shareScene,[](ID3D11Texture2D* t){return shares.leave(t);}};}
const Feature feature{.add=add,.settings=settings,.enabled=enabled};
}
