#pragma once
#include "structures.hooks.h"
#include <filesystem>

// The .hooks files name every part of AviUtl2 by its address in 2.1.22, and resolve.py makes the .hooks.h files and the
// table of addresses from them. After a change:
//   uvx --with numpy --with pefile --with capstone python tools/resolve.py src/host/addresses.h src/host/*.hooks
//       src/features/*/*.hooks src/app/*.hooks --versions FOLDER --rewritten 0x1e7090 --tolerant
// --tolerant lets the plugin use functions that are only similar to the known ones.
namespace host {
using Build=avihook::Build<Known>;
}
inline std::filesystem::path fileOf(HMODULE module){
    wchar_t file[32768]{};
    const auto n=GetModuleFileNameW(module,file,32768);
    return n && n<32768?file:L"";
}
inline std::filesystem::path hostFile(){return fileOf(nullptr);}
extern "C" IMAGE_DOS_HEADER __ImageBase; // of this plugin
// PreviewDirect.ini, or nothing if the path is too long.
inline const std::filesystem::path& iniFile(){
    static const auto file=[]{auto f=fileOf(reinterpret_cast<HMODULE>(&__ImageBase));return f.empty()?f:f.replace_extension(L".ini");}();
    return file;
}
constexpr size_t bufferSize=0x88; // of a FigureBuffer
inline gpu::FigureBuffer* newBuffer(UINT w,UINT h,UINT format){
    constexpr size_t room=bufferSize+0x100; // it may have grown
    const auto memory=gpu::alloc(room);
    memset(memory,0,room);
    return gpu::makeFigureBuffer(memory,w,h,format);
}
inline ID3D11DeviceContext* hostContext(){return gpu::service()->context();}
