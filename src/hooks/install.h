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
    patterns::rdata=nsb::Image::fromModule(GetModuleHandleW(nullptr))->section(".rdata");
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
    // Each part is left out if the host has changed in a place that it uses or another plugin has patched it there. The
    // others go on without it.
    display::add(*g,*disk);
    if(!csv.empty())measure::add(*g,*disk);
    shapes::add(*g,*disk);
    texts::add(*g,*disk);
    patterns::add(*g,*disk);
    tags::add(*g,*disk);
    movies::add(*g,*disk);
    reads::add(*g,*disk);
    blocks::add(*g,*disk);
    stills::add(*g,*disk);
    DWORD64 base{};
    if(const auto f=RtlLookupFunctionEntry(DWORD64(models::drawCode()),&base,nullptr)){
        const auto size=f->EndAddress-f->BeginAddress;
        models::materialSize=size==1697?0x60:size==2577?0x68:0;
    }
    if(models::materialSize)models::add(*g,*disk);
    drawing::add(*g,*disk);
    buffers::add(*g,*disk);
    sizes::add(*g,*disk);
    lending::add(*g,*disk);
    shaders::add(*g,*disk);
    vertices::add(*g,*disk);
    if(player::hasAll(*disk) && (player::lookTimer=player::fineTimer()))player::add(*g,*disk);
    if(!g->empty())g->enable();
    hooks=g.release();
    if(sizes::added)nsb::sharing={buffers::shareScene,[](ID3D11Texture2D* t){return buffers::shares.leave(t);}};
    // The host loads these later from the same place.
    scriptsReady=scriptsJit::install(LoadLibraryW((folder/L"luaJIT.dll").c_str()));
    scriptsReady|=scriptsLua::install(LoadLibraryW((folder/L"lua.dll").c_str()));
    return true;
} catch(...){return false;}
}
