#pragma once
#include <d2dbasetypes.h>
#include <immintrin.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace preview {
// Cubic curves as four points in a row. Cut into n parts of the same length in t, no part is further than .75*bend/n/n
// from the curve.
inline __m128 twoPoints(const D2D1_POINT_2F* p){return _mm_loadu_ps(&p->x);}
inline float bendSquared(const D2D1_POINT_2F* p){
    const __m128 b=twoPoints(p+1);
    __m128 d=_mm_add_ps(_mm_sub_ps(twoPoints(p),_mm_add_ps(b,b)),twoPoints(p+2)); // the second differences
    d=_mm_andnot_ps(_mm_set1_ps(-0.f),d);
    d=_mm_max_ps(d,_mm_movehl_ps(d,d));
    d=_mm_mul_ps(d,d);
    return _mm_cvtss_f32(_mm_add_ss(d,_mm_shuffle_ps(d,d,1)));
}
inline float bend(const D2D1_POINT_2F* p){return std::sqrt(bendSquared(p));}
// The n points behind the first one, with the end of the curve as the last. Takes room for cutRoom more: most curves need
// up to four, and always making four spares a branch that nothing can predict.
constexpr int cutRoom=4;
inline void cut(const D2D1_POINT_2F* p,int n,D2D1_POINT_2F* out){
    const __m128 ab=twoPoints(p),cd=twoPoints(p+2),three=_mm_set1_ps(3);
    const __m128 a=_mm_movelh_ps(ab,ab),b=_mm_movehl_ps(ab,ab),c=_mm_movelh_ps(cd,cd),d=_mm_movehl_ps(cd,cd);
    const __m128 k1=_mm_mul_ps(three,_mm_sub_ps(b,a)),k2=_mm_mul_ps(three,_mm_add_ps(_mm_sub_ps(a,_mm_add_ps(b,b)),c)),
                 k3=_mm_add_ps(_mm_sub_ps(d,a),_mm_mul_ps(three,_mm_sub_ps(b,c)));
    const __m128 each=_mm_set1_ps(1.f/float(n)),two=_mm_set1_ps(2);
    __m128 at=_mm_setr_ps(1,1,2,2);
    for(int i=0;i<4 || i<n;i+=2,at=_mm_add_ps(at,two)){
        const __m128 t=_mm_mul_ps(at,each);
        _mm_storeu_ps(&out[i].x,_mm_add_ps(_mm_mul_ps(_mm_add_ps(_mm_mul_ps(_mm_add_ps(_mm_mul_ps(k3,t),k2),t),k1),t),a));
    }
    out[n-1]=p[3];
}
// From the first point to the last. A line has the other two at its thirds, so everything can take it for a curve.
struct Curve {
    D2D1_POINT_2F points[4];
    static __m128 twice(const D2D1_POINT_2F& p){return _mm_castpd_ps(_mm_loaddup_pd(reinterpret_cast<const double*>(&p)));}
    // Both points twice.
    static void line(__m128 a,__m128 b,Curve* to){
        const __m128 between=_mm_add_ps(a,_mm_mul_ps(_mm_sub_ps(b,a),_mm_setr_ps(1/3.f,1/3.f,2/3.f,2/3.f)));
        _mm_storeu_ps(&to->points[0].x,_mm_shuffle_ps(a,between,_MM_SHUFFLE(1,0,1,0)));
        _mm_storeu_ps(&to->points[2].x,_mm_shuffle_ps(between,b,_MM_SHUFFLE(3,2,3,2)));
    }
    static Curve line(D2D1_POINT_2F a,D2D1_POINT_2F b){
        Curve c;
        line(twice(a),twice(b),&c);
        return c;
    }
    bool isLine() const {const auto c=line(points[0],points[3]);return !memcmp(&c,this,sizeof c);}
};
// A std::vector that leaves what it adds unset.
template<class T>class Row {
public:
    T* add(size_t n){
        if(count+n>room){
            const size_t larger=(count+n)*2;
            auto more=std::make_unique_for_overwrite<T[]>(larger); // may throw
            if(count)memcpy(more.get(),all.get(),count*sizeof(T));
            all=std::move(more);
            room=larger;
        }
        count+=n;
        return all.get()+count-n;
    }
    void clear(){count=0;}
    size_t size() const {return count;}
    bool empty() const {return !count;}
    const T* data() const {return all.get();}
    const T& back() const {return all[count-1];}
    const T& operator[](size_t i) const {return all[i];}
private:
    std::unique_ptr<T[]> all;
    size_t count=0,room=0;
};
}
