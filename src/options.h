#pragma once
#include "hooks/install.h"
namespace {
fs::path iniFile;
template<class Use>void eachSetting(Use use){for(const auto part:features())for(auto& s:part->settings)use(s);}
Setting* setting(int id){
    Setting* found=nullptr;
    eachSetting([&](auto& s){if(s.id==id)found=&s;});
    return found;
}
bool usable(const Setting& s){return hooks && s.found();}
bool active(const Setting& s){return s.chosen && usable(s) && (!s.parent || active(*setting(s.parent)));}
void applyOptions(){
    eachSetting([](auto& s){for(auto& w:s.switches)if(w.on)*w.on=active(s);});
    for(const auto part:features())if(part->changed)part->changed();
}
// Functions that are only similar may not do what we think. While they are in use, the settings file names this pair of
// host and plugin. If the last run left it there, it did not end properly, and the same pair does not guess again.
// Another AviUtl2 that is running already may have written that name, so only the first one keeps it.
constexpr wchar_t guessing[]=L"Guessing",gaveUp[]=L"GuessFailed";
HANDLE firstHere{};
std::wstring pairName(){
    const auto image=reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
    const auto header=reinterpret_cast<const IMAGE_NT_HEADERS*>(image+reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
    wchar_t name[64];
    swprintf_s(name,L"%08lx-%08lx-" PREVIEW_VERSION,header->FileHeader.TimeDateStamp,header->OptionalHeader.SizeOfImage);
    return name;
}
std::wstring note(const wchar_t* key){
    wchar_t text[64]{};
    GetPrivateProfileStringW(L"PreviewDirect",key,L"",text,64,iniFile.c_str());
    return text;
}
void setNote(const wchar_t* key,const wchar_t* text){WritePrivateProfileStringW(L"PreviewDirect",key,text,iniFile.c_str());}
void loadSettings(){
    wchar_t file[32768]{};
    HMODULE self{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&loadSettings),&self);
    const auto n=GetModuleFileNameW(self,file,32768);
    if(!n || n>=32768)return;
    iniFile=fs::path(file).replace_extension(L".ini");
    eachSetting([](auto& s){s.chosen=GetPrivateProfileIntW(L"PreviewDirect",s.key,1,iniFile.c_str())!=0;});
    const auto pair=pairName();
    // Windows closes it with the program, however that ends. The others must not hold on to it.
    firstHere=CreateMutexW(nullptr,FALSE,(L"PreviewDirect-"+std::to_wstring(std::hash<std::wstring>{}(iniFile.native()))).c_str());
    if(firstHere && GetLastError()==ERROR_ALREADY_EXISTS)CloseHandle(std::exchange(firstHere,nullptr));
    if(firstHere && note(guessing)==pair){
        setNote(gaveUp,pair.c_str());
        nsb::log(L"PreviewDirect: 近い関数を使った前回が正常に終了しなかったため、この AviUtl2 では使いません");
    }
    if(firstHere && !note(guessing).empty())setNote(guessing,nullptr);
    noGuesses=note(gaveUp)==pair;
}
void markGuesses(bool running){
    if(firstHere && !host::Build::functions(avihook::Match::similar).empty())setNote(guessing,running?pairName().c_str():nullptr);
    if(firstHere && !running)CloseHandle(std::exchange(firstHere,nullptr));
}
bool saveSettings(){
    bool saved=!iniFile.empty();
    eachSetting([&](auto& s){saved=saved && WritePrivateProfileStringW(L"PreviewDirect",s.key,s.chosen?L"1":L"0",iniFile.c_str());});
    return saved;
}
}
