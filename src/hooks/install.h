#pragma once
#include "play_state.h"
namespace {
bool install() try {
    wchar_t file[32768]{};
    auto n=GetModuleFileNameW(nullptr,file,32768);
    if(!n || n>=32768)return false;
    auto disk=nsb::Image::fromFile(file);
    if(!disk || !host::find(*disk))return false;
    rdata=nsb::Image::fromModule(GetModuleHandleW(nullptr))->section(".rdata");
    // Another plugin may have patched the same code. Each part is only used while it is as the file has it.
    const auto same=[&](std::initializer_list<uint32_t> names,size_t bytes=32){
        return std::all_of(names.begin(),names.end(),[&](uint32_t r){return !memcmp(disk->at(host::rva(r)),host::base+host::rva(r),bytes);});
    };
    if(!same({0x28ba30,0x1f0c40,0x830e0,0x1f2a70,0x1f21f0,0x1f2880,0x89d7b,0x8fd3c}))return false;
    auto folder=fs::path(file).parent_path();
    if(fs::is_regular_file(folder/L"PreviewBench.flag")){
        csv=folder/L"bench.csv";
        // Thread cycle counts tick at the TSC rate; calibrate it once against the performance counter.
        LARGE_INTEGER f{},a{},b{};
        QueryPerformanceFrequency(&f);QueryPerformanceCounter(&a);
        auto r0=__rdtsc();
        Sleep(50);
        auto r1=__rdtsc();
        QueryPerformanceCounter(&b);
        tscHz=double(r1-r0)*f.QuadPart/double(b.QuadPart-a.QuadPart);
    }
    auto g=std::make_unique<avihook::Group>();
    const auto hook=[&](uint32_t name,auto replacement,auto& original){g->add(host::entry(*disk,name),replacement,original);};
    hook(0x1f0c40,readFrame,readOriginal);
    hook(0x830e0,displayFrame,displayOriginal);
    if(!csv.empty() && same({0x29a590,0x29a69e}))
        hook(0x29a590,renderTask,renderOriginal);
    bool compatible=same({0x29ce30,0x29b930,0x29bad0,0x29b9ca,0x29bba5,0x29bbe2,0x29bf1a,0x29c024,0x1f4850,0x2eb4c4});
    if(compatible)
        hook(0x29bad0,drawFigure,drawOriginal);
    compatible=compatible && same({0x1b7630,0x294b55,0x1b77eb,0x139ea0,0x2923a0,0x292560,0x12d920,0x1c1690,0x139d90,0x136ca0,0x12f8e0});
    if(compatible)
        hook(0x1b7630,loadFigure,loadOriginal);
    const bool sameText=same({0x1f7fd0,0x1f8001,0x1f8041,0x1f8080,0x1f80b0,0x1f8100,0x1ebc40,0x1ebc7a,0x1ebcf4,0x1feee0,0x1f8cd0,0x1f8d55,0x1f909f,0x1f9133,
                0x1ebe20,0x1ebf5b,0x1f9bf0,0x1f9c28,0x1f9600,0x1f966d,0x1f7d80,0x1f7d9f,0x1bbafa,0x1bbb07,0x1bc9b5,0x1bca01,0x27a34d,0x27a359});
    if(sameText){
        hook(0x1f7fd0,renderText,textOriginal);
        hook(0x1ebe20,drawOutline,outlineOriginal);
        hook(0x1f9bf0,colorGlyph,colorOriginal);
        hook(0x1f9600,textImage,imageOriginal);
        hook(0x1f7d80,strikeLine,strikeOriginal);
    }
    if(same({0x13570},0x1ec) && same({0x134f0},0x7d))
        hook(0x13570,buildRegex,regexOriginal);
    knownOutlineCall=sameText && same({0x1f8d78},0xe8) && same({0x1f927a},0x2c);
    if(same({0xbb670},0x1e0))
        hook(0xbb670,searchTag,searchOriginal);
    if(same({0x1b9570},0xbb) && same({0x1b9930},0x40) && same({0x2913b0},0x102) && same({0x22ad0},0x40))
        hook(0x1b9570,preloadMovie,preloadOriginal);
    if(same({0x24b5b0},0x1e9) && same({0x2b300},0x87) && same({0x1e6320},0x1c0) && same({0x22330}))
        hook(0x1e6320,convertPicture,convertOriginal);
    if(same({0x2f98b0},0x90) && same({0x2b300},0x87)){
        hook(0x2f98cc,alignedAlloc,allocOriginal);
        hook(0x2f98b0,alignedFree,freeOriginal);
    }
    if(same({0x29090},0x70))
        hook(0x29090,loadStill,stillOriginal);
    const auto modelCode=avihook::functions(*disk);
    for(const auto& f:modelCode)if(f.BeginAddress==host::rva(0x1e7090)){
        const auto size=f.EndAddress-f.BeginAddress;
        materialSize=size==1697?0x60:size==2577?0x68:0;
    }
    if(materialSize && same({0x1623a0},0x2c5) && same({0x24c60,0x1e7090,0x294300})){
        hook(0x24c60,getModel,getModelOriginal);
        hook(0x1e7090,drawModel,drawModelOriginal);
        hook(0x294300,output,outputOriginal);
    }
    const bool sameDraw=same({0x136ca0},0x7e0) && same({0x1f2b30},0x100) && same({0x1f4850,0x2eb4c4});
    if(sameDraw){
        hook(0x136ca0,drawObject,objectOriginal);
        hook(0x1f2b30,copyFrame,frameOriginal);
    }
    copyParts=sameDraw;
    const bool sameBuffers=same({0x29090},0x3b0) && same({0x137490},0x2f0) && same({0x1f50a0,0x200870,0x2006b0,0x1f5510,0x1f55f0,0x1f56c0,
        0x1ebc40,0x1f4fe0,0x237580,0x23ca10,0x23d680,0x2eb4c4,0x1f4850});
    shareStills=viewsReady=sameBuffers;
    if(sameBuffers){
        hook(0x1f50a0,cloneBuffer,cloneOriginal);
        lendCopies=sameDraw && same({0x1b11b0},0xbef) && same({0x1f4780},0xc3);
        if(lendCopies){
            hook(0x1f4780,makeBuffer,makeOriginal);
            hook(0x137490,drawInto,intoOriginal);
        }
        hook(0x200870,releaseTexture,releaseOriginal);
        hook(0x2006b0,createTexture,createOriginal);
        if(same({0x2717a0},0x496) && same({0x26dd40},0x8d) && same({0x1f1330},0x16f) && same({0x2726d0,0x1ee000})){
            hook(0x1f1330,loadShader,loadShaderOriginal);
            hook(0x2726d0,findShader,findShaderOriginal);
            hook(0x2717a0,scriptShader,scriptShaderOriginal);
            hook(0x26dd40,sourceView,sourceViewOriginal);
        }
        hook(0x1f5510,resourceView,resourceOriginal);
        hook(0x1f55f0,targetView,targetOriginal);
        hook(0x1f56c0,accessView,accessOriginal);
        hook(0x1ebc40,getSurface,surfaceOriginal);
        hook(0x1f4fe0,copyRegion,regionOriginal);
        hook(0x237580,describeInput,inputOriginal);
        hook(0x23ca10,sourcePicture,sourceOriginal);
        hook(0x23d680,resultPicture,resultOriginal);
    }
    if(same({0x206920,0x139c70},0x5c)){
        hook(0x206920,sendPositions,positionsOriginal);
        hook(0x139c70,sendNormals,normalsOriginal);
    }
    const bool sameWait=same({0x28ba70,0x28bbd8,0x28bc0c,0x28bc34,0x28bca2,0x28bd00,0x28be2e,0x2df918,0x2df920}) && same({0x4c6f98},8);
    waitTimer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if(sameWait && waitTimer)
        hook(0x28ba70,updateVideo,updateOriginal);
    g->enable();
    hooks=g.release();
    // The host loads these later from the same place.
    scriptsReady=scriptsJit::install(LoadLibraryW((folder/L"luaJIT.dll").c_str()));
    scriptsReady|=scriptsLua::install(LoadLibraryW((folder/L"lua.dll").c_str()));
    return true;
} catch(...){return false;}
}
