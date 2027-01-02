#pragma once
#include "structures.hooks.h"
#include <filesystem>

// The .hooks files name every part of AviUtl2 by its address in 2.1.22, and resolve.py makes the .hooks.h files and the
// table of addresses from them. After a change:
//   uvx --with numpy --with pefile --with capstone python tools/resolve.py src/host/addresses.h src/host/*.hooks
//       src/features/*/*.hooks --versions FOLDER --rewritten 0x1e7090 --tolerant
// --tolerant lets the plugin use functions that are only similar to the known ones.
// For a new build of AviUtl2 run tools/newhost.py, put the build into FOLDER, and run resolve.py again.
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
// DirectPreview.ini, or nothing if the path is too long.
inline const std::filesystem::path& iniFile(){
    static const auto file=[]{auto f=fileOf(reinterpret_cast<HMODULE>(&__ImageBase));return f.empty()?f:f.replace_extension(L".ini");}();
    return file;
}
constexpr size_t bufferSize=0x88; // of a FigureBuffer
constexpr size_t bufferRoom=bufferSize+0x100; // it may have grown
inline gpu::FigureBuffer* newBuffer(UINT w,UINT h,UINT format){
    const auto memory=gpu::alloc(bufferRoom);
    memset(memory,0,bufferRoom);
    try{return gpu::makeFigureBuffer(memory,w,h,format);}
    catch(...){gpu::freeSized(memory,bufferRoom);throw;} // there is no texture of that size
}
inline void dropBuffer(gpu::FigureBuffer* made){ // from newBuffer(), and nobody else has it
    gpu::endFigureBuffer(made);
    gpu::freeSized(made,bufferRoom);
}
inline ID3D11DeviceContext* hostContext(){return gpu::service()->context();}
