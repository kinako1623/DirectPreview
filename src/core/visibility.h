#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace preview {
// The pixels a centered picture can touch on the target, with a pixel to spare on each side. m is the matrix in the
// host's shader constants, a row for each output. False if a corner is behind the eye.
struct Area { uint32_t left,top,right,bottom; };
inline bool landing(const float* m,uint32_t width,uint32_t height,uint32_t targetW,uint32_t targetH,Area& area){
    float x0=1e9f,y0=1e9f,x1=-1e9f,y1=-1e9f;
    for(int i=0;i<4;i++){
        const float x=(i&1?.5f:-.5f)*width,y=(i&2?.5f:-.5f)*height;
        const auto row=[&](int k){return x*m[k*4]+y*m[k*4+1]+m[k*4+3];};
        const float w=row(3),px=(row(0)/w+1)*.5f*targetW,py=(1-row(1)/w)*.5f*targetH;
        if(!(w>1e-4f) || !std::isfinite(px+py))return false;
        x0=std::min(x0,px);x1=std::max(x1,px);y0=std::min(y0,py);y1=std::max(y1,py);
    }
    const auto at=[](float v,uint32_t n){return uint32_t(std::clamp(v,0.f,float(n)));};
    area={at(std::floor(x0)-1,targetW),at(std::floor(y0)-1,targetH),at(std::ceil(x1)+1,targetW),at(std::ceil(y1)+1,targetH)};
    return true;
}
}
