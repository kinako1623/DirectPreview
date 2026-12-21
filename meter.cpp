// Benchmark only: counts preview updates without changing anything, so a run without
// PreviewDirect can be measured at the same call sites PreviewDirect counts.
#include "hooks.h"
#include "compatibility.h"
#include "plugin2.h"
#include <intrin.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <vector>
namespace {
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
using Display=uintptr_t(*)(void*,void*);
Display displayOriginal{};
const auto base=reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
avihook::Group* hooks{};
EDIT_HANDLE* editor{};
fs::path csv;
std::mutex gate;
bool watching=false;
uint64_t displayed=0;
Clock::time_point first{},last{};
uintptr_t displayFrame(void* target,void* image){
    auto site=_ReturnAddress();
    auto ret=displayOriginal(target,image);
    if(site==base+0x89d80 || site==base+0x8fd41){
        std::lock_guard lock(gate);
        if(watching){
            last=Clock::now();
            if(!displayed++)first=last;
        }
    }
    return ret;
}
void onState(void*){
    bool playing=editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_PLAY;
    std::lock_guard lock(gate);
    if(!playing && watching && displayed && !csv.empty()){
        auto sec=std::chrono::duration<double>(last-first).count();
        std::error_code e;
        bool fresh=!fs::exists(csv,e) || fs::file_size(csv,e)==0;
        std::ofstream f(csv,std::ios::app);
        if(fresh)f<<"displayed,fps\n";
        f<<displayed<<','<<(sec>0?(displayed-1)/sec:0)<<'\n';
    }
    if(playing)displayed=0;
    watching=playing;
}
bool install() try {
    wchar_t file[32768]{};
    auto n=GetModuleFileNameW(nullptr,file,32768);
    if(!n || n>=32768)return false;
    std::ifstream stream(file,std::ios::binary|std::ios::ate);
    if(stream.tellg()!=6291456)return false;
    std::vector<uint8_t> bytes(6291456);
    stream.seekg(0);
    if(!stream.read(reinterpret_cast<char*>(bytes.data()),bytes.size()) ||
       !avihook::compat::digestMatches(bytes.data(),6291456,"241655D93E232AF882DE2AEFB640A2E5553E31ECA287A2748622D4AAF96E8C66"))return false;
    auto disk=nsb::Image::fromFile(file);
    if(!disk)return false;
    for(auto r:{0x830e0,0x89d7b,0x8fd3c})
        if(memcmp(disk->at(r),base+r,32))return false;
    auto folder=fs::path(file).parent_path();
    if(fs::is_regular_file(folder/L"PreviewBench.flag"))csv=folder/L"meter.csv";
    auto g=std::make_unique<avihook::Group>();
    g->add("48 89 5C 24 18 55 56 57 48 81 EC 90 00 00 00 48 8B 05 9A 8F 4E 00",displayFrame,displayOriginal);
    g->enable();
    hooks=g.release();
    return true;
} catch(...){return false;}
}
EXTERN_C __declspec(dllexport) DWORD RequiredVersion(){return 2012200;}
EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(){
    static COMMON_PLUGIN_TABLE info{L"PreviewMeter",L"PreviewMeter プレビュー更新の計測専用"};
    return &info;
}
EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host){
    editor=host->create_edit_handle();
    if(editor && install())host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_STATE,nullptr,onState);
}
EXTERN_C __declspec(dllexport) void UninitializePlugin(){
    if(hooks && hooks->close()){delete hooks;hooks=nullptr;}
    if(hooks){
        HMODULE pin{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&displayFrame),&pin);
    }
}
