#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace preview {
struct Matrix { float m[4][4]; };
struct Plane {
    float x,y,d,pad;
    double at(double u,double v) const {return x*u+y*v+d;}
};
struct Crop {
    uint32_t left,top,right,bottom;
    Plane planes[4];
};
static_assert(sizeof(Crop)==80);
enum class Visibility { full,partial,outside };

// Intersect the source quad with -W <= X,Y <= W before perspective division.
// The inequalities remain linear even for a quad crossing the eye plane.
inline Visibility visiblePart(const Matrix& world,const Matrix& projection,
                              unsigned width,unsigned height,bool flipX,bool flipY,Crop& crop){
    float m[3][3];
    for(int i=0;i<3;++i){
        auto row=world.m[i==2?3:i];
        for(int j=0;j<3;++j){
            const int k=j==2?3:j;
            m[i][j]=row[0]*projection.m[0][k]+row[1]*projection.m[1][k]+
                    row[2]*projection.m[2][k]+row[3]*projection.m[3][k];
            if(!std::isfinite(m[i][j]))return Visibility::full;
        }
    }
    const float hw=width*.5f,hh=height*.5f;
    bool allInside=true;
    for(unsigned i=0;i<4;++i){
        const int k=i/2;
        const float side=(i&1)?-1.f:1.f;
        const float a=(m[0][2]+side*m[0][k])*(flipX?-1.f:1.f);
        const float b=(m[1][2]+side*m[1][k])*(flipY?-1.f:1.f);
        const float c=m[2][2]+side*m[2][k];
        const float radius=hw*std::abs(a)+hh*std::abs(b);
        // Retain the sampling footprint at the screen edges and allow for
        // roundoff in the host's matrix product and GPU vertex transform.
        const float margin=3.f*(std::abs(a)+std::abs(b))+
            0.0001f*(1+radius+std::abs(m[2][2])+std::abs(m[2][k]));
        if(!std::isfinite(radius+margin+std::abs(c)))return Visibility::full;
        if(c+radius+margin<0)return Visibility::outside;
        if(c-radius+margin<0)allInside=false;
        crop.planes[i]={a,b,(c+margin)-hw*a-hh*b,0};
    }
    if(allInside)return Visibility::full;

    struct Point { double x,y; };
    Point p[2][12]{};
    p[0][1]={double(width),0};p[0][2]={double(width),double(height)};p[0][3]={0,double(height)};
    unsigned count=4,source=0;
    for(const Plane& plane:crop.planes){
        auto src=p[source],dst=p[source^1];
        unsigned n=0;
        auto a=src[count-1];
        double da=plane.at(a.x,a.y);
        for(unsigned j=0;j<count;++j){
            auto b=src[j];
            double db=plane.at(b.x,b.y);
            if((da>=0)!=(db>=0)){
                const double t=da/(da-db);
                dst[n++]={a.x+t*(b.x-a.x),a.y+t*(b.y-a.y)};
            }
            if(db>=0)dst[n++]=b;
            a=b;da=db;
        }
        if(!n)return Visibility::outside;
        source^=1;count=n;
    }
    double x0=width,x1=0,y0=height,y1=0;
    for(unsigned i=0;i<count;++i){
        auto q=p[source][i];
        x0=std::min(x0,q.x);x1=std::max(x1,q.x);
        y0=std::min(y0,q.y);y1=std::max(y1,q.y);
    }
    crop.left=unsigned(std::max(0.0,std::floor(x0)));
    crop.top=unsigned(std::max(0.0,std::floor(y0)));
    crop.right=std::min(width,unsigned(std::ceil(x1)));
    crop.bottom=std::min(height,unsigned(std::ceil(y1)));
    return crop.left<crop.right && crop.top<crop.bottom?Visibility::partial:Visibility::outside;
}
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
