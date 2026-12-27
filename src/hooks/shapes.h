#pragma once
#include "state.h"
namespace {
using DrawFigure=FigureBuffer**(*)(Figure*,FigureBuffer**,void*,UINT,UINT,const float*,float,BYTE,UINT);
DrawFigure drawOriginal{};
// A draw has no transform of its own. Keep the input context only within
// this one synchronous loader call, including when scenes are nested.
using Path=host::Layout<See<0x29bad0,0x10,2>>;
using LoadFigure=FigureBuffer**(*)(void*,FigureBuffer**,void*);
LoadFigure loadOriginal{};
struct FigureInput { void* effect; FigureBuffer** out; void* ctx; bool keepNative; };
thread_local FigureInput input{};
FigureBuffer** loadFigure(void* self,FigureBuffer** out,void* ctx){
    struct Restore { FigureInput prev; ~Restore(){input=prev;} } restore{input};
    input={};
    if(_ReturnAddress()==host::at<0x294b6e>() && ctx){
        // The play event can arrive while the host is already drawing the
        // first frame. Finish an in-progress native pass in the same mode.
        struct Pass {
            void* scene; UINT frame; uint64_t renderingId;
            bool operator==(const Pass&) const =default;
        };
        thread_local Pass native{};
        Pass pass{field<void*>(ctx),field<UINT>(ctx,Context::at<0xc>()),field<uint64_t>(ctx,Context::at<0x30>())};
        if(!watching)native=pass;
        input={self,out,ctx,pass==native};
    }
    return loadOriginal(self,out,ctx);
}
// Never evaluate expressions, scripts or random movement a second time.
bool plainNumber(const BYTE* item){
    auto motion=field<const BYTE*>(item,0x68);
    if(!motion || (field<UINT>(item,0xc0)&8))return false;
    auto vt=field<const BYTE*>(motion);
    return vt==host::at<0x4a3a00>() || vt==host::at<0x4a3a70>() || vt==host::at<0x4a45d8>();
}
// Reads many members at fixed places, so loadFigure is only hooked while all code that uses them is the same.
preview::Visibility figureVisibility(void* scene,UINT w,UINT h,preview::Crop& crop,bool& camera){
    constexpr auto full=preview::Visibility::full;
    auto ctx=input.ctx;
    if(!ctx || field<void*>(ctx)!=scene || !input.effect || field<void*>(input.effect)!=host::at<0x4a9f68>())return full;
    // Only a single layer with a standard output and a known target.
    // A group, a deformation, a secondary pass or a light may need pixels
    // that are outside the view at the time the source is drawn.
    auto obj=field<BYTE*>(ctx,0x40), targets=field<BYTE*>(ctx,0x70), target=field<BYTE*>(ctx,0xd0);
    if(!obj || !targets || !target || field<UINT>(target,8)-1>=16384 || field<UINT>(target,12)-1>=16384 ||
       field<UINT>(ctx,0x16c) || field<WORD>(ctx,0x172) || field<UINT>(ctx,0x174) ||
       field<BYTE>(ctx,0x38) || field<UINT>(ctx,0xc0) || field<UINT>(ctx,0xc8) ||
       field<void*>(target,0x98)!=field<void*>(target,0xa0) ||
       field<void*>(target,0xb0)!=field<void*>(target,0xb8))return full;
    for(UINT pos:{0xe8u,0xf8u,0x108u,0x118u,0x128u,0x138u,0x148u,0x150u})
        if(field<void*>(ctx,pos))return full;
    auto first=field<BYTE*>(targets);
    if(!first || field<BYTE*>(targets,8)!=first+16 || field<void*>(first)!=obj)return full;
    if(auto cam=field<BYTE*>(ctx,0xd8)){
        auto effects=field<BYTE*>(cam,0x18);
        if(!effects || effects==field<BYTE*>(cam,0x20))return full;
        auto effect=field<BYTE*>(effects);
        if(!effect || field<void*>(effect)!=host::at<0x4a5e08>() || field<float>(effect,0x17a0)!=0)return full;
        camera=true;
    }
    auto begin=field<BYTE*>(obj,0x18),end=field<BYTE*>(obj,0x20);
    auto bytes=uintptr_t(end)-uintptr_t(begin);
    if(!begin || bytes<32 || bytes>16*256 || bytes%16 || field<void*>(begin)!=input.effect)return full;
    auto output=field<BYTE*>(begin,16);
    if(!output || field<void*>(output)!=host::at<0x4a6390>() || field<int>(output,0x1108))return full;
    bool flipX=false,flipY=false;
    for(auto p=begin+32;p!=end;p+=16){
        auto effect=field<BYTE*>(p);
        if(!effect)return full;
        if(field<BYTE>(effect,0x5a))continue;
        auto vt=field<void*>(effect);
        if(vt==host::at<0x4a46b8>()){
            flipX^=field<BYTE>(effect,0xe8)!=0;
            flipY^=field<BYTE>(effect,0xa8)!=0;
        }else if(vt==host::at<0x4a8278>()){
            for(UINT pos:{0x78u,0x1b0u,0x2e8u,0x420u,0x558u,0x690u})
                if(!plainNumber(effect+pos))return full;
        }else return full;
    }
    for(UINT pos:{0x120u,0x258u,0x390u,0x920u,0xa58u,0xb90u,0x520u,0x658u,0x790u,0xd20u,0xe58u,0xf90u})
        if(!plainNumber(output+pos))return full;
    // Reuse the host's evaluated camera, pivot and perspective for this frame.
    alignas(32) BYTE view[192]{};
    alignas(32) preview::Matrix world{},projection{};
    using Output=void*(*)(void*,void*,void*,void*);
    using MakeMatrix=void*(*)(void*,preview::Matrix*);
    reinterpret_cast<Output>(host::at<0x139ea0>())(output,view,ctx,nullptr);
    auto release=reinterpret_cast<void(*)(void*)>(host::at<0x12d920>());
    // In the common 2D case, accept a fully visible rectangle without
    // constructing either matrix. Only the full projection may reject it.
    if(!camera && field<float>(view,8)==0 && field<float>(view,12)==0 &&
       field<float>(view,16)==0 && field<float>(view,20)==0 &&
       field<float>(view,36)==0 && field<float>(view,40)==0 && field<float>(view,44)==0 &&
       2*std::abs(field<float>(view))+w*std::abs(field<float>(view,24))<=field<UINT>(target,8) &&
       2*std::abs(field<float>(view,4))+h*std::abs(field<float>(view,28))<=field<UINT>(target,12)){
        release(view);
        return full;
    }
    reinterpret_cast<MakeMatrix>(host::at<0x2923a0>())(view,&world);
    reinterpret_cast<MakeMatrix>(host::at<0x292560>())(view,&projection);
    release(view);
    return preview::visiblePart(world,projection,w,h,flipX,flipY,crop);
}
FigureBuffer** drawFigure(Figure* shape,FigureBuffer** out,void* scene,UINT w,UINT h,
                          const float* rgba,float line,BYTE rounded,UINT format){
    auto original=[&]{return drawOriginal(shape,out,scene,w,h,rgba,line,rounded,format);};
    if(_ReturnAddress()!=host::at<0x29b9cf>() || !watching || !direct || input.keepNative || !shape || !out || !rgba ||
       !w || !h || w>16384 || h>16384 || format || shape->kind()==1)return original();
    auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    if(!service || *reinterpret_cast<UINT*>(service+Service::at<0x138>())!=DXGI_FORMAT_R16G16B16A16_FLOAT)return original();
    auto dc=*reinterpret_cast<ID3D11DeviceContext**>(service+Service::at<0x110>());
    if(!dc)return original();
    preview::Crop crop{};
    bool camera=false;
    const preview::Crop* clip=nullptr;
#ifndef PREVIEW_UNCLIPPED
    if(gpuFigures && input.out==out){
        auto result=figureVisibility(scene,w,h,crop,camera);
        if(result==preview::Visibility::outside){
            std::lock_guard lock(figureGate);
            if(watching && direct && gpuFigures){
                ++stats.culled;
                stats.cameraCulled+=camera;
                stats.skippedPixels+=w*h;
                *out=nullptr;
                return out;
            }
        }else if(result==preview::Visibility::partial)clip=&crop;
    }
#endif
    if(!shape->path() || (shape->kind()==2 && (line*2>=w || line*2>=h)))return original();
    const float offset=shape->kind()==3?0.5f:0.f;
    const float width=w-2*offset,height=h-2*offset;
    float scale;
    memcpy(&scale,static_cast<const BYTE*>(shape->path())+Path::at<0x10>(),sizeof scale);
    // The host draws a line around a path that is smaller by its width.
    const bool stroked=scale>0 && line*2<std::min(width*scale,height*scale);
    if(gpuFigures && width>0 && height>0 && w<=preview::FigurePainter::side && h<=preview::FigurePainter::side &&
       !(scale>0 && rounded) && (!stroked || gpuStrokes)){
        preview::ComPtr<ID2D1PathGeometry> path;
        using MakePath=ID2D1PathGeometry**(*)(void*,ID2D1PathGeometry**,float,float,float,float);
        const float less=stroked?line/scale:0,from=less*.5f+offset;
        reinterpret_cast<MakePath>(host::at<0x29ce30>())(shape->path(),&path,from,from,width-less,height-less);
        preview::Outline outline(w,h,rgba);
        preview::Stroke stroke;
        ID2D1SimplifiedGeometrySink* sink=&outline;
        if(stroked)sink=&stroke;
        if(path && SUCCEEDED(path->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES,nullptr,0.0625f,sink))
           && (stroked?stroke.sides(line*.5f,outline):SUCCEEDED(outline.Close()))){
            std::lock_guard lock(figureGate);
            auto allocate=[&]{
                *out=newBuffer(w,h,DXGI_FORMAT_R16G16B16A16_FLOAT);
                return (*out)->texture();
            };
            const bool painted=watching && painter.paint(dc,outline.data,allocate,clip);
            // Without a texture there is nothing to hand back. Let the host draw it and handle the
            // shortage. Only the empty holder (136 bytes) is lost.
            if(painted && !(*out)->texture())*out=nullptr;
            else if(painted){
                if(clip){
                    ++stats.clipped;
                    stats.cameraClipped+=camera;
                    stats.skippedPixels+=w*h-(crop.right-crop.left)*(crop.bottom-crop.top);
                }
                ++stats.shaderDraws;
                return out;
            }
        }
    }
    auto result=original();
    std::lock_guard lock(figureGate);
    if(watching)++stats.draws;
    return result;
}
}
