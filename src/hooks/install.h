#pragma once
#include "play_state.h"
#include "log.h"
namespace {
void markGuesses(bool running);
// Tells what an update of AviUtl2 has changed, for a report from somebody whose version we have not seen.
void logChanges(){
    const auto list=[](avihook::Match how){
        std::wstring text;
        wchar_t name[16];
        for(const auto function:host::Build::functions(how)){swprintf_s(name,L" %#x",function);text+=name;}
        return text;
    };
    const auto moved=list(avihook::Match::loose),guessed=list(avihook::Match::similar),missing=list(avihook::Match::none);
    if(!moved.empty())nsb::log(L"PreviewDirect: 構造体が変わったため位置を読み直した関数%ls",moved.c_str());
    if(!guessed.empty())nsb::log(L"PreviewDirect: 寛容モードで、近いものを使った関数%ls",guessed.c_str());
    if(!missing.empty())nsb::log(L"PreviewDirect: 見つからない関数%ls。これを使う機能は働きません",missing.c_str());
}
bool noGuesses=false; // leave out functions that are only similar to the known ones
bool install() try {
    wchar_t file[32768]{};
    auto n=GetModuleFileNameW(nullptr,file,32768);
    if(!n || n>=32768)return false;
    auto disk=nsb::Image::fromFile(file);
    if(!disk)return false;
    host::Build::find(*disk,noGuesses);
    logChanges();
    markGuesses(true);
    rdata=nsb::Image::fromModule(GetModuleHandleW(nullptr))->section(".rdata");
    // Each part asks for every place it uses and for the structures it reads, and is left out if the host has changed
    // there or another plugin has patched it. The others go on without it.
    const auto same=[&](std::initializer_list<uint32_t> names){return host::Build::ready(*disk,names);};
    // For what depends on more than the calls and members that See names, or has a double in the host: no guesses.
    const auto sure=[&](std::initializer_list<uint32_t> names){return host::Build::ready(*disk,names,avihook::Match::loose);};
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
    bool any=false;
    const auto hook=[&](uint32_t name,auto replacement,auto& original){any=true;g->add(host::Build::rva(name),replacement,original);};
    const bool gpu=same({0x5c2918,0x12c6e0,0x2eb4c4,0x1f4850,0x1f2b30}) && Service::sound() && Context::sound() && FigureBuffer::Members::sound();
    if(gpu && same({0x28b870,0x28ba30,0x28ba35,0x1f0c40,0x830e0,0x1f21f0,0x89d7b,0x89d80,0x8fd3c,0x8fd41,0x1f0da0,0x1f2a70,0x1f2880,0x1e6320,0x28ba70}) &&
       Playback::sound() && Panel::sound() && Target::Members::sound() && Picture::Members::sound() && Shader::sound() && Shown::sound()){
        hook(0x1f0c40,readFrame,readOriginal);
        hook(0x830e0,displayFrame,displayOriginal);
        hook(0x28b870,queuePicture,queueOriginal);
    }
    if(!csv.empty() && sure({0x29a590,0x4be298,0x4beb10}) && Worker::sound())
        hook(0x29a590,renderTask,renderOriginal);
    if(gpu && same({0x29ce30,0x29bad0}) && sure({0x29b930,0x29b9cf}) && Figure::Members::sound() && Path::sound()){
        hook(0x29bad0,drawFigure,drawOriginal);
    }
    const bool sameText=gpu && same({0x1f7fd0,0x1f8100,0x1ebc40,0x1feee0,0x1f8cd0,0x1f8da6,0x1ebe20,0x1f9bf0,0x1f9600,
        0x1bbb07,0x1bca06,0x27a359,0x5c2808,0x29bad0}) && sure({0x1f7d80}) && Text::sound() && Drawing::sound();
    if(sameText){
        hook(0x1f7fd0,renderText,textOriginal);
        hook(0x1ebe20,drawOutline,outlineOriginal);
        hook(0x1f9bf0,colorGlyph,colorOriginal);
        hook(0x1f9600,textImage,imageOriginal);
        hook(0x1f7d80,strikeLine,strikeOriginal);
    }
    if(same({0x13570,0x134f0}))
        hook(0x13570,buildRegex,regexOriginal);
    if(same({0xbb670,0x2eb4c4}))
        hook(0xbb670,searchTag,searchOriginal);
    if(same({0x12c6e0,0x1b9570,0x1b9930,0x2913b0,0x22ad0,0x1c1690}) && Movie::sound() && Pictures::sound() && Context::sound() && MovieObject::sound())
        hook(0x1b9570,preloadMovie,preloadOriginal);
    if(same({0x24b5b0,0x24b74c,0x2b300,0x1e6320,0x22330}) && Picture::Members::sound() && Memory::Members::sound() && Reading::sound())
        hook(0x1e6320,convertPicture,convertOriginal);
    if(same({0x2f98b0,0x2f98cc,0x2b300})){
        hook(0x2f98cc,alignedAlloc,allocOriginal);
        hook(0x2f98b0,alignedFree,freeOriginal);
    }
    if(same({0x29090}) && Stills::sound())
        hook(0x29090,loadStill,stillOriginal);
    const auto modelCode=avihook::functions(*disk);
    for(const auto& f:modelCode)if(f.BeginAddress==host::Build::rva(0x1e7090)){
        const auto size=f.EndAddress-f.BeginAddress;
        materialSize=size==1697?0x60:size==2577?0x68:0;
    }
    if(gpu && materialSize && sure({0x1623a0,0x1624d9,0x24c60,0x1e7090,0x294300})){
        hook(0x24c60,getModel,getModelOriginal);
        hook(0x1e7090,drawModel,drawModelOriginal);
        hook(0x294300,output,outputOriginal);
    }
    const bool sameDraw=gpu && same({0x136ca0,0x1370c8,0x1f2b30}) && Values::sound() && Effect::sound() && Target::Members::sound();
    if(sameDraw){
        hook(0x136ca0,drawObject,objectOriginal);
        hook(0x1f2b30,copyFrame,frameOriginal);
    }
    copyParts=sameDraw;
    const bool sameBuffers=gpu && same({0x29090,0x291ea,0x137490,0x137665,0x1f50a0,0x200870,0x2006b0,0xd22b0,0x1f5510,0x1f55f0,0x1f56c0,
        0x1ebc40,0x1f4fe0,0x237580,0x23ca10,0x23d680}) && Store::sound() && Kept::sound() && Held::sound();
    viewsReady=sameBuffers;
    // These functions make and drop a FigureBuffer of the known size.
    sameSize=sameBuffers && sure({0x1f0c40,0x1f50a0,0x1f4850,0x26dd40});
    lendCopies=false;
    if(sameBuffers){
        hook(0x1f50a0,cloneBuffer,cloneOriginal);
        lendCopies=sameDraw && sure({0x1b11b0,0x1b1b93,0x1f4780,0x137490,0x137665});
        if(lendCopies){
            hook(0x1f4780,makeBuffer,makeOriginal);
            hook(0x137490,drawInto,intoOriginal);
        }
        hook(0x200870,releaseTexture,releaseOriginal);
        hook(0x2006b0,createTexture,createOriginal);
        if(sameSize && same({0x2717a0,0x26dd40,0x1f1330,0x2726d0,0x1ee000,0x5c2f50}) && ShaderBuffer::Members::sound() && Api::sound()){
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
    if(gpu && sure({0x206920,0x139c70}) && Vertices::Members::sound()){
        hook(0x206920,sendPositions,positionsOriginal);
        hook(0x139c70,sendNormals,normalsOriginal);
    }
    if(same({0x28ba70,0x28b6f0,0x2df918,0x2df920,0x4c6f98,0x7f370,0x28afa7,0x28afac,0x28bec0,0x2077e0,0x2b300,0x2eb4c4,0x2eb490,0x2f98b0}) &&
       sure({0x28c170,0x2078d0}) && Player::sound() && Scene::sound() && Memory::Members::sound() && Voice::sound() && (lookTimer=fineTimer())){
        hook(0x28ba70,updateVideo,updateOriginal);
        hook(0x7f370,setTimer,timerOriginal);
        hook(0x28c170,updateSound,soundOriginal);
        hook(0x2078d0,queueSound,queueSoundOriginal);
    }
    if(any)g->enable();
    hooks=g.release();
    if(sameSize)nsb::sharing={shareScene,[](ID3D11Texture2D* t){return shares.leave(t);}};
    // The host loads these later from the same place.
    scriptsReady=scriptsJit::install(LoadLibraryW((folder/L"luaJIT.dll").c_str()));
    scriptsReady|=scriptsLua::install(LoadLibraryW((folder/L"lua.dll").c_str()));
    return true;
} catch(...){return false;}
}
