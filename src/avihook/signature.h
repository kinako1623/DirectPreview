#pragma once
#include "pattern.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace avihook {
inline nsb::Pattern parse(std::string_view text) {
    auto p = nsb::Pattern::parse(text);
    if (!p.ok || !p.caps.empty() || p.bytes.size() < 5 || p.bytes.size() > 256 ||
        !std::all_of(p.fixed.begin(), p.fixed.begin()+5, [](bool b){return b;}))
        throw std::invalid_argument("Use 5 to 256 hex bytes or ??, first five bytes must be fixed");
    return p;
}

inline std::span<const RUNTIME_FUNCTION> functions(const nsb::Image& image) {
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.at(0));
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.at(dos->e_lfanew));
    if (!nt || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        throw std::runtime_error("Expected x64 image");
    auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!dir.VirtualAddress || !dir.Size || uint64_t(dir.VirtualAddress)+dir.Size > image.size() ||
        dir.Size % sizeof(RUNTIME_FUNCTION))
        throw std::runtime_error("Invalid x64 function table");
    return {reinterpret_cast<const RUNTIME_FUNCTION*>(image.at(dir.VirtualAddress)), dir.Size/sizeof(RUNTIME_FUNCTION)};
}

inline std::span<const uint8_t> functionBytes(const nsb::Image& image, const RUNTIME_FUNCTION& fn) {
    auto code = image.section(".text");
    if (code.empty() || fn.BeginAddress >= fn.EndAddress || fn.EndAddress > image.size() ||
        fn.BeginAddress < image.rva(code.data()) || fn.EndAddress > image.rva(code.data())+code.size()) return {};
    return {image.at(fn.BeginAddress), fn.EndAddress-fn.BeginAddress};
}

// Extend a short entry only through contiguous unwind records linked to it.
inline std::span<const uint8_t> entryBytes(const nsb::Image& image,
        std::span<const RUNTIME_FUNCTION> table, size_t first, size_t wanted=256) {
    const auto& root=table[first];
    auto bytes=functionBytes(image,root);
    if (bytes.empty() || bytes.size()>=wanted || root.UnwindData>=image.size() ||
        (*image.at(root.UnwindData)&32)) return bytes;
    for (size_t i=first+1;i<table.size() && bytes.size()<wanted;++i) {
        const auto& part=table[i];
        if (part.BeginAddress!=root.BeginAddress+bytes.size() || functionBytes(image,part).empty() ||
            uint64_t(part.UnwindData)+4>image.size()) break;
        const auto info=image.at(part.UnwindData);
        if (!(info[0]&32)) break;
        auto link=uint64_t(part.UnwindData)+4+4*((info[2]+1)/2);
        if (link+sizeof(RUNTIME_FUNCTION)>image.size()) break;
        RUNTIME_FUNCTION parent;
        std::memcpy(&parent,image.at(static_cast<uint32_t>(link)),sizeof(parent));
        auto end=table.end(); // the part that this one belongs to may come later
        auto owner=std::lower_bound(table.begin()+first,end,parent.BeginAddress,
            [](const auto& f,uint32_t pos){return f.BeginAddress<pos;});
        if (owner==end || std::memcmp(&*owner,&parent,sizeof(parent))) break;
        bytes={bytes.data(),part.EndAddress-root.BeginAddress};
    }
    return bytes;
}

inline std::vector<uint32_t> entries(const nsb::Image& image, const nsb::Pattern& pattern) {
    std::vector<uint32_t> hits;
    auto table=functions(image);
    for (size_t i=0;i<table.size();++i) {
        auto& fn=table[i];
        auto bytes=entryBytes(image,table,i,pattern.bytes.size());
        if (bytes.size() >= pattern.bytes.size() && nsb::matchAt(bytes.data(),fn.BeginAddress,pattern))
            hits.push_back(fn.BeginAddress);
    }
    return hits;
}

inline std::string derive(const std::vector<std::pair<nsb::Image,uint32_t>>& inputs) {
    std::vector<std::span<const uint8_t>> heads;
    size_t length=256;
    for (auto& [image,rva] : inputs) {
        auto table=functions(image);
        auto fn=std::find_if(table.begin(),table.end(),[&](auto& f){return f.BeginAddress==rva;});
        if (fn==table.end()) throw std::runtime_error("RVA not found in function table");
        auto bytes=entryBytes(image,table,fn-table.begin());
        heads.push_back(bytes);
        length=(std::min)(length,bytes.size());
    }
    if (heads.empty() || length<5) throw std::runtime_error("No usable function entry");
    std::string result;
    for (size_t i=0; i<length; ++i) {
        if (i) result+=' ';
        auto b=heads.front()[i];
        if (std::all_of(heads.begin(),heads.end(),[&](auto bytes){return bytes[i]==b;})) {
            constexpr char hex[]="0123456789ABCDEF";
            result+=hex[b>>4]; result+=hex[b&15];
        } else result+="??";
        if (i+1!=(std::min)(size_t{64},length) && i+1!=length) continue;
        auto pattern=parse(result);
        if (std::all_of(inputs.begin(),inputs.end(),[&](const auto& item){
            return entries(item.first,pattern)==std::vector<uint32_t>{item.second};
        })) return result;
    }
    throw std::runtime_error("No unique common pattern within 256 bytes");
}
}

namespace hookkit = avihook;
