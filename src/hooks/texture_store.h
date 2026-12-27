#pragma once
#include "copies.h"
namespace {
using Store=host::Layout<See<0xd22b0,0xa0>,See<0xd22b0,0xa8>,See<0x200870,0xa8>>;
using Kept=host::Layout<See<0x200870,0x20,1>,See<0x2006b0,0x20,3>,See<0x200870,0x58>,See<0x2006b0,0x58>>; // in the service: the limit in MiB and the Store
using Held=host::Layout<See<0x200870,0x8,9>>; // a texture with its description
std::atomic<bool> keepRoom{true},roomy{false}; // roomy: while the host plays or saves
using ReleaseTexture=uint64_t(*)(ID3D11Texture2D**,void*,double,double);
ReleaseTexture releaseOriginal{};
uint64_t releaseTexture(ID3D11Texture2D** at,void* b,double c,double d){
    if(!*at)return releaseOriginal(at,b,c,d);
    if(shares.leave(*at))return std::exchange(*at,nullptr)->Release();
    if(!preview::views.on && !roomy)return releaseOriginal(at,b,c,d);
    // What the host's store of released textures does not take or drops for it is gone.
    const auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    const auto desc=field<D3D11_TEXTURE2D_DESC>(at,Held::at<0x8>());
    const auto before=field<uint64_t>(service,Kept::at<0x58>()+Store::at<0xa8>());
    const auto result=releaseOriginal(at,b,c,d);
    const auto gone=int64_t(before+preview::Room::bytes(desc)-field<uint64_t>(service,Kept::at<0x58>()+Store::at<0xa8>()));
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
using CreateTexture=void(*)(ID3D11Texture2D**,const D3D11_TEXTURE2D_DESC*,const void*,double);
CreateTexture createOriginal{};
void createTexture(ID3D11Texture2D** at,const D3D11_TEXTURE2D_DESC* wanted,const void* data,double d){
    const auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    const auto desc=*wanted;
    const auto before=field<uint64_t>(service,Kept::at<0x58>()+Store::at<0xa8>());
    createOriginal(at,wanted,data,d);
    if(!roomy || field<uint64_t>(service,Kept::at<0x58>()+Store::at<0xa8>())<before)return; // one was there
    const auto more=preview::room.missed(desc,GetTickCount64());
    if(!more)return;
    std::atomic_ref limit(*reinterpret_cast<uint64_t*>(service+Kept::at<0x58>()+Store::at<0xa0>()));
    const auto now=limit.load();
    if(now && now+more<=preview::room.most([]{return mostRoom(hostContext());},GetTickCount64()))limit=now+more;
}
void usualRoom(){
    const auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    preview::room.clear();
    if(createOriginal && service)std::atomic_ref(*reinterpret_cast<uint64_t*>(service+Kept::at<0x58>()+Store::at<0xa0>()))=uint64_t(std::max(field<int>(service,Kept::at<0x20>()),0))<<20;
}
void resourceView(FigureBuffer* b,void* x,void* y,void* z){
    preview::views.get(b->texture(),&b->resource(),[&](auto){resourceOriginal(b,x,y,z);});
}
void targetView(FigureBuffer* b,void* x,void* y,void* z){
    ownCopy(b);
    preview::views.get(b->texture(),&b->target(),[&](auto){targetOriginal(b,x,y,z);});
}
void accessView(FigureBuffer* b,void* x,void* y,void* z){
    ownCopy(b);
    preview::views.get(b->texture(),&b->access(),[&](auto){accessOriginal(b,x,y,z);});
}
using GetSurface=void*(*)(void*,FigureBuffer*,double);
GetSurface surfaceOriginal{};
void* getSurface(void* out,FigureBuffer* b,double d){ownCopy(b);return surfaceOriginal(out,b,d);}
using CopyRegion=void(*)(FigureBuffer*,FigureBuffer*,int,int,int,int);
CopyRegion regionOriginal{};
void copyRegion(FigureBuffer* to,FigureBuffer* from,int x,int y,int w,int h){ownCopy(to);regionOriginal(to,from,x,y,w,h);}
using DescribeInput=void(*)(void*,void*,void*,void*,FigureBuffer*); // just before a filter plugin gets its picture
DescribeInput inputOriginal{};
void describeInput(void* effect,void* context,void* a,void* b,FigureBuffer* picture){ownCopy(picture);inputOriginal(effect,context,a,b,picture);}
using NamedPicture=FigureBuffer*(*)(void*,uint64_t,uint64_t);
NamedPicture sourceOriginal{},resultOriginal{};
FigureBuffer* sourcePicture(void* name,uint64_t a,uint64_t b){const auto p=sourceOriginal(name,a,b);ownCopy(p);return p;}
FigureBuffer* resultPicture(void* name,uint64_t a,uint64_t b){const auto p=resultOriginal(name,a,b);ownCopy(p);return p;}
}
