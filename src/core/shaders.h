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
        const auto word=reinterpret_cast<const UINT UNALIGNED*>(code+from);
        bool all=false;
        for(size_t k=2;k<words;){
            const UINT op=word[k]&0x7ff;
            UINT length=(word[k]>>24)&0x7f;
            if(op==13 || op==53 || op-101<3){
                if(op==13 || op>101)return false; // discard, or an output with a meaning of its own
                if(k+2>=words)return false;
                if(op==53)length=word[k+1]; // custom data
                else{ // dcl_output
                    const UINT operand=word[k+1];
                    if(all || ((operand>>12)&0xff)!=2 || (operand&0xf0)!=0xf0 || word[k+2])return false;
                    all=true;
                }
            }
            if(!length)return false;
            k+=length;
        }
        return all;
    }
    return false;
}
}
