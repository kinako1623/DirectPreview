#pragma once
#include "copies.h"
namespace buffers {
std::atomic<bool> keepViews{true},keepRoom{true},roomy{false}; // roomy: while the host plays or saves
uint64_t releaseTexture(Held* at,void* b,double c,double d){
    if(!at->texture())return original::releaseTexture(at,b,c,d);
    if(shares.leave(at->texture()))return std::exchange(at->texture(),nullptr)->Release();
    if(!preview::views.on && !roomy)return original::releaseTexture(at,b,c,d);
    // What the host's store of released textures does not take or drops for it is gone.
    const auto desc=at->desc();
    const auto before=kept()->store().used();
    const auto result=original::releaseTexture(at,b,c,d);
    const auto gone=int64_t(before+preview::Room::bytes(desc)-kept()->store().used());
    if(gone>0 && preview::views.on)preview::views.released(gone);
    if(roomy)preview::room.released(desc,gone>0,GetTickCount64());
    return result;
}
// Up to half of the video memory Windows grants the process. The setting itself stays as it is.
uint64_t mostRoom(ID3D11DeviceContext* context){
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIAdapter3> memory;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    context->GetDevice(&device);
    if(FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter.As(&memory)) ||
       FAILED(memory->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)))return 0;
    return info.Budget/2;
}
void createTexture(Held* at,const D3D11_TEXTURE2D_DESC* wanted,const void* data,double d){
    const auto desc=*wanted;
    const auto before=kept()->store().used();
    original::createTexture(at,wanted,data,d);
    if(!roomy || kept()->store().used()<before)return; // one was there
    const auto more=preview::room.missed(desc,GetTickCount64());
    if(!more)return;
    std::atomic_ref limit(kept()->store().limit());
    const auto now=limit.load();
    if(now && now+more<=preview::room.most([]{return mostRoom(hostContext());},GetTickCount64()))limit=now+more;
}
void usualRoom(){
    preview::room.clear();
    if(added && kept())std::atomic_ref(kept()->store().limit())=uint64_t(std::max(kept()->limit(),0))<<20;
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
    preview::views.on=playing && keepViews && added;
    roomy=keepRoom && added && !editing;
    if(!roomy)usualRoom();
    if(!playing)preview::views.clear();
}
const Feature feature{.add=add,.settings=settings,.enabled=[]{preview::commands.asker=&cloning;},.turn=turn};
}
