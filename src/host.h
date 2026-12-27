#pragma once
#include "addresses.h"
#include "hooks.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <string>

// The sources name every part of AviUtl2 by its address in 2.1.22. find() looks up where the running build has it.
namespace host {
inline const auto base=reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
inline std::array<uint32_t,std::size(places)> found{};

constexpr size_t indexOf(uint32_t name){
    size_t i=0;
    while(i<std::size(places) && places[i].name!=name)i++;
    return i;
}
template<uint32_t name>const uint8_t* at(){
    constexpr auto i=indexOf(name);
    static_assert(i<std::size(places),"Run addresses.py");
    return base+found[i];
}
inline uint32_t rva(uint32_t name){return found[indexOf(name)];}

inline int64_t target(const nsb::Image& image,uint32_t function,uint32_t at,uint32_t next){
    int32_t delta;
    memcpy(&delta,image.at(function+at),sizeof delta);
    return int64_t(function)+next+delta;
}
// All or nothing: every function used has to be in this build exactly once and unchanged but for its moved operands.
// ponytail: a function that is only called from these may still have changed. Its first bytes are not looked at.
inline bool find(const nsb::Image& image){
    std::array<uint32_t,std::size(functions)> start{};
    const auto table=avihook::functions(image);
    for(size_t i=0;i<std::size(functions);i++){
        const auto& f=functions[i];
        const auto linked=f.parent<0?0:target(image,start[f.parent],f.at,f.next);
        for(const auto& entry:table){
            const auto code=avihook::functionBytes(image,entry);
            if(code.size()!=f.size || (f.parent>=0 && entry.BeginAddress!=linked))continue;
            uint64_t hash=0xcbf29ce484222325;
            auto mask=masks+f.firstMask;
            const auto last=mask+f.masks;
            for(uint32_t at=0;at<f.size;at++){
                if(mask!=last && at==*mask+4u)mask++;
                const bool moved=mask!=last && at>=*mask;
                hash=(hash^(moved?0:code[at]))*0x100000001b3;
            }
            if(hash!=f.hash)continue;
            if(start[i])return false;
            start[i]=entry.BeginAddress;
        }
        if(!start[i])return false;
    }
    for(size_t i=0;i<std::size(places);i++){
        const auto& p=places[i];
        const auto to=p.next?target(image,start[p.function],p.at,p.next):int64_t(start[p.function])+p.at;
        if(to<=0 || to>=image.size())return false;
        found[i]=uint32_t(to);
    }
    return true;
}
// The exact bytes at the start of a function, which Group::add looks up and checks again before patching.
inline std::string entry(const nsb::Image& image,uint32_t name){
    const auto start=rva(name);
    const auto table=avihook::functions(image);
    const auto f=std::lower_bound(table.begin(),table.end(),start,[](const auto& e,uint32_t key){return e.BeginAddress<key;});
    std::string text;
    char byte[4];
    for(uint32_t i=0;i<std::min(64ul,f->EndAddress-start);i++){
        sprintf_s(byte,"%02X ",*image.at(start+i));
        text+=byte;
    }
    text.pop_back();
    return text;
}
}
