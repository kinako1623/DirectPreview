#pragma once
#include <smmintrin.h>
#include <cstdint>

namespace preview {
// The pixels a centered picture can touch on the target, with a pixel to spare on each side. m is the matrix in the
// host's shader constants, a row for each output. False if a corner is behind the eye.
struct Area { uint32_t left,top,right,bottom; };
inline bool landing(const float* m,uint32_t width,uint32_t height,uint32_t targetW,uint32_t targetH,Area& area){
    // The four corners at once.
    const __m128i sizes=_mm_setr_epi32(int(width),int(height),int(targetW),int(targetH));
    const __m128 size=_mm_mul_ps(_mm_cvtepi32_ps(sizes),_mm_set1_ps(.5f)); // half of each
    const __m128 x=_mm_xor_ps(_mm_shuffle_ps(size,size,0x00),_mm_setr_ps(-0.f,0,-0.f,0));
    const __m128 y=_mm_xor_ps(_mm_shuffle_ps(size,size,0x55),_mm_setr_ps(-0.f,-0.f,0,0));
    const auto row=[&](int k){
        const __m128 v=_mm_loadu_ps(m+k*4);
        return _mm_add_ps(_mm_add_ps(_mm_mul_ps(x,_mm_shuffle_ps(v,v,0x00)),_mm_mul_ps(y,_mm_shuffle_ps(v,v,0x55))),_mm_shuffle_ps(v,v,0xff));
    };
    const __m128 w=row(3),one=_mm_set1_ps(1);
    const __m128 px=_mm_mul_ps(_mm_add_ps(_mm_div_ps(row(0),w),one),_mm_shuffle_ps(size,size,0xaa));
    const __m128 py=_mm_mul_ps(_mm_sub_ps(one,_mm_div_ps(row(1),w)),_mm_shuffle_ps(size,size,0xff));
    const __m128 all=_mm_add_ps(px,py),zero=_mm_setzero_ps();
    if(_mm_movemask_ps(_mm_and_ps(_mm_cmpgt_ps(w,_mm_set1_ps(1e-4f)),_mm_cmpeq_ps(_mm_sub_ps(all,all),zero)))!=15)return false; // finite
    // Least x and y, and least -x and -y, so that all four are rounded down.
    const __m128 xy0=_mm_unpacklo_ps(px,py),xy1=_mm_unpackhi_ps(px,py),sign=_mm_set1_ps(-0.f);
    const __m128 least=_mm_min_ps(xy0,xy1),most=_mm_max_ps(xy0,xy1);
    __m128 v=_mm_min_ps(_mm_movelh_ps(least,_mm_xor_ps(most,sign)),_mm_shuffle_ps(least,_mm_xor_ps(most,sign),0xee));
    v=_mm_xor_ps(_mm_sub_ps(_mm_floor_ps(v),one),_mm_setr_ps(0,0,-0.f,-0.f));
    v=_mm_min_ps(_mm_max_ps(v,zero),_mm_cvtepi32_ps(_mm_shuffle_epi32(sizes,0xee)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&area),_mm_cvttps_epi32(v));
    return true;
}
}
