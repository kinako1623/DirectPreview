#pragma once
#include <windows.h>
#include <cstring>

namespace preview {
// Whether a compiled pixel shader gives every pixel it runs for all four channels of its one output.
inline bool writesAll(const void* data,size_t size){
    const auto code=static_cast<const BYTE*>(data);
    const auto number=[&](size_t at){UINT v=0;if(at+4<=size)memcpy(&v,code+at,4);return v;};
    if(!code || size<32 || memcmp(code,"DXBC",4))return false;
    for(UINT i=0;i<number(28);i++){
        const size_t part=number(32+size_t(i)*4),from=part+8;
        if(from+8>size)return false;
        if(memcmp(code+part,"SHEX",4) && memcmp(code+part,"SHDR",4))continue;
        const size_t words=number(from+4); // with the two in front of the first instruction
        if(from+words*4>size || number(from)>>16)return false; // 0: a pixel shader
        bool all=false;
        for(size_t k=2;k<words;){
            const size_t at=from+k*4;
            const UINT op=number(at)&0x7ff,length=op==53?number(at+4):(number(at)>>24)&0x7f; // 53: custom data
            if(op==13 || op==102 || op==103)return false; // discard, or an output with a meaning of its own
            if(op==101){ // dcl_output
                const UINT operand=number(at+4);
                if(all || ((operand>>12)&0xff)!=2 || (operand&0xf0)!=0xf0 || number(at+8))return false;
                all=true;
            }
            if(!length)return false;
            k+=length;
        }
        return all;
    }
    return false;
}
}
