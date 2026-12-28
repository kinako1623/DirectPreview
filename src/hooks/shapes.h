#pragma once
#include "state.h"
namespace {
using DrawFigure=FigureBuffer**(*)(Figure*,FigureBuffer**,void*,UINT,UINT,const float*,float,BYTE,UINT);
DrawFigure drawOriginal{};
using Path=host::Layout<See<0x29bad0,0x10,2>>;
FigureBuffer** drawFigure(Figure* shape,FigureBuffer** out,void* scene,UINT w,UINT h,
                          const float* rgba,float line,BYTE rounded,UINT format){
    auto original=[&]{return drawOriginal(shape,out,scene,w,h,rgba,line,rounded,format);};
    if(_ReturnAddress()!=host::at<0x29b9cf>() || !watching || !direct || !shape || !out || !rgba ||
       !w || !h || w>16384 || h>16384 || format || shape->kind()==1)return original();
    auto service=*reinterpret_cast<BYTE* const*>(host::at<0x5c2918>());
    if(!service || *reinterpret_cast<UINT*>(service+Service::at<0x138>())!=DXGI_FORMAT_R16G16B16A16_FLOAT)return original();
    auto dc=*reinterpret_cast<ID3D11DeviceContext**>(service+Service::at<0x110>());
    if(!dc)return original();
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
            const bool painted=watching && painter.paint(dc,outline.data,allocate);
            // Without a texture there is nothing to hand back. Let the host draw it and handle the
            // shortage. Only the empty holder (136 bytes) is lost.
            if(painted && !(*out)->texture())*out=nullptr;
            else if(painted){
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
