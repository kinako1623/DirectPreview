#pragma once
#include "app.h"
namespace {
bool noGuesses=false; // leave out functions that are only similar to the known ones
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
    GetPrivateProfileStringW(L"DirectPreview",key,L"",text,64,iniFile().c_str());
    return text;
}
void setNote(const wchar_t* key,const wchar_t* text){WritePrivateProfileStringW(L"DirectPreview",key,text,iniFile().c_str());}
void loadSettings(){
    if(iniFile().empty())return;
    // The plugin was called PreviewDirect until 0.17.4. Its settings stay in their old section until new ones are saved.
    MoveFileW(fs::path(iniFile()).replace_filename(L"PreviewDirect.ini").c_str(),iniFile().c_str()); // not if we have our own
    eachSetting([](auto& s){
        const auto before=GetPrivateProfileIntW(L"PreviewDirect",s.key,s.usual,iniFile().c_str());
        s.chosen=GetPrivateProfileIntW(L"DirectPreview",s.key,before,iniFile().c_str())!=0;
    });
    const auto pair=pairName();
    // Windows closes it with the program, however that ends. The others must not hold on to it.
    firstHere=CreateMutexW(nullptr,FALSE,(L"DirectPreview-"+std::to_wstring(std::hash<std::wstring>{}(iniFile().native()))).c_str());
    if(firstHere && GetLastError()==ERROR_ALREADY_EXISTS)CloseHandle(std::exchange(firstHere,nullptr));
    if(firstHere && note(guessing)==pair){
        setNote(gaveUp,pair.c_str());
        host::log(L"近い関数を使った前回が正常に終了しなかったため、この AviUtl2 では使いません");
    }
    if(firstHere && !note(guessing).empty())setNote(guessing,nullptr);
    noGuesses=note(gaveUp)==pair;
}
void markGuesses(bool running){
    if(firstHere && !host::Build::functions(avihook::Match::similar).empty())setNote(guessing,running?pairName().c_str():nullptr);
    if(firstHere && !running)CloseHandle(std::exchange(firstHere,nullptr));
}
bool saveSettings(){
    bool saved=!iniFile().empty();
    eachSetting([&](auto& s){saved=saved && WritePrivateProfileStringW(L"DirectPreview",s.key,s.chosen?L"1":L"0",iniFile().c_str());});
    return saved;
}
}
