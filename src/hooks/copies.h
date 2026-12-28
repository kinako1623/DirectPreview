#pragma once
#include "state.h"
#include "visibility.h"
#include "gpu_image.h"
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
// For a blend mode the host copies the whole frame before each draw, and its shaders read from that copy only the
// pixel they are about to write. Copy the part the picture lands on.
std::atomic<bool> copyParts{true};
using Values=host::Layout<See<0x136ca0,0x1030>>; // of an output effect for this frame
using Effect=host::Layout<See<0x136ca0,0x20,1>>;
struct Landing { const float* matrix; const FigureBuffer* picture; };
thread_local Landing drawing{};
using DrawObject=uint64_t(*)(BYTE*,BYTE*,BYTE*,FigureBuffer*);
DrawObject objectOriginal{};
uint64_t drawObject(BYTE* effect,BYTE* context,BYTE* target,FigureBuffer* picture){
    struct Restore { Landing prev; ~Restore(){drawing=prev;} } restore{drawing};
    // The host fills in the matrix before it copies the frame. Other shapes than a plain rectangle stay with the host.
    drawing={reinterpret_cast<const float*>(field<BYTE*>(effect,Effect::at<0x20>())+Values::at<0x1030>()),field<void*>(context,Context::at<0x118>())?nullptr:picture};
    return objectOriginal(effect,context,target,picture);
}
using DrawInto=uint64_t(*)(BYTE*,void*,FigureBuffer*,FigureBuffer*,void*);
DrawInto intoOriginal{};
uint64_t drawInto(BYTE* effect,void* how,FigureBuffer* target,FigureBuffer* picture,void* shape){ // the same into a buffer
    struct Restore { Landing prev; ~Restore(){drawing=prev;} } restore{drawing};
    drawing={reinterpret_cast<const float*>(field<BYTE*>(effect,Effect::at<0x20>())+Values::at<0x1030>()),shape?nullptr:picture};
    return intoOriginal(effect,how,target,picture,shape);
}
using CopyFrame=FigureBuffer**(*)(Target*,FigureBuffer**,uint64_t,double);
CopyFrame frameOriginal{};
FigureBuffer** copyFrame(Target* target,FigureBuffer** out,uint64_t asIs,double d){
    preview::Area area;
    const UINT w=target->w(),h=target->h();
    if(_ReturnAddress()!=host::at<0x1370c8>() || !copyParts || !drawing.picture || !(asIs&0xff) || target->samples()!=1 ||
       !preview::landing(drawing.matrix,drawing.picture->w(),drawing.picture->h(),w,h,area))return frameOriginal(target,out,asIs,d);
    *out=newBuffer(w,h,field<UINT>(target->service(),Service::at<0x138>()));
    markUnset(*out);
    if(area.left<area.right && area.top<area.bottom){
        const D3D11_BOX box{area.left,area.top,0,area.right,area.bottom,1};
        hostContext()->CopySubresourceRegion((*out)->texture(),0,area.left,area.top,0,target->texture(),0,&box);
    }
    return out;
}
// Every still picture object gets a copy of the cached picture in full size. Share the cached one instead. The host
// writes through a target or access view, a Direct2D surface or copyRegion, and hands textures out to filter
// plugins. Each of them goes through ownCopy first.
std::atomic<bool> shareStills{true};
bool sameSize=false; // FigureBuffer is as we know it, so a copy of its bytes and one more reference make another one
preview::Shares shares;
void ownCopy(FigureBuffer* b){
    if(!b || !b->texture() || !shares.has(b->texture()))return;
    struct { ID3D11Texture2D* texture; D3D11_TEXTURE2D_DESC desc; } made{nullptr,b->desc()};
    const auto desc=b->desc();
    reinterpret_cast<void(*)(void*,const D3D11_TEXTURE2D_DESC*,const void*,double)>(host::at<0x2006b0>())(&made,&desc,nullptr,0);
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
        s[Service::at<0x110>()/sizeof(void*)]=&context;
        return s;
    }();
    filling={buffer,std::exchange(buffer->service(),const_cast<void*>(static_cast<const void*>(service.data()))),part,share};
}
// Splitting a picture into objects copies it for each of them.
using MakeBuffer=FigureBuffer*(*)(FigureBuffer*,UINT,UINT,double);
MakeBuffer makeOriginal{};
FigureBuffer* makeBuffer(FigureBuffer* at,UINT w,UINT h,double d){
    if(_ReturnAddress()!=host::at<0x1b1b93>() || !shareStills || !lendCopies)return makeOriginal(at,w,h,d);
    const auto made=makeOriginal(at,0,0,d); // without a texture
    made->w()=w;made->h()=h;
    takeCopy(made,true);
    return made;
}
using CloneBuffer=FigureBuffer**(*)(FigureBuffer*,FigureBuffer**,double);
CloneBuffer cloneOriginal{};
using MakeView=void(*)(FigureBuffer*,void*,void*,void*);
MakeView resourceOriginal{},targetOriginal{},accessOriginal{};
thread_local const void* cloneSite{};
const void* cloning(){return cloneSite;}
FigureBuffer** cloneBuffer(FigureBuffer* from,FigureBuffer** out,double d){
    const auto site=_ReturnAddress();
    struct Site { ~Site(){cloneSite=nullptr;} } done;
    cloneSite=site;
    // A script that draws with a blend mode copies its target here and at once a second time in the same way.
    if(site==host::at<0x137665>() && copyParts){
        preview::Area part;
        *out=newBuffer(from->w(),from->h(),from->format());
        markUnset(*out);
        if(lendCopies && drawing.picture && preview::landing(drawing.matrix,drawing.picture->w(),drawing.picture->h(),from->w(),from->h(),part))takeCopy(*out,false,part);
        return out;
    }
    if(site!=host::at<0x291ea>() || !shareStills || !from->texture())return cloneOriginal(from,out,d);
    if(!from->resource())reinterpret_cast<MakeView>(host::at<0x1f5510>())(from,nullptr,nullptr,nullptr);
    const auto made=static_cast<FigureBuffer*>(hostAlloc(FigureBuffer::size));
    memcpy(made,from,FigureBuffer::size);
    made->target()=nullptr;made->access()=nullptr;
    if(made->resource())made->resource()->AddRef();
    shares.add(made->texture());
    *out=made;
    return out;
}
}
