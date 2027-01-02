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
// Another AviUtl2 that is running already may have written that name, so only the first one keeps it and guesses.
// If the program failed in a similar function that we hook, only that one is left out. If it failed in a hook of ours, or in
// what that has called, all that its feature relies on are.
constexpr wchar_t guessing[]=L"Guessing",gaveUp[]=L"GuessFailed",suspects[]=L"GuessSuspects",refusals[]=L"GuessRefused";
HANDLE firstHere{};
std::vector<uint32_t> notAgain;
struct Guesser { std::vector<const void*> at; std::wstring functions; }; // what to leave out if it fails at one of these
std::vector<Guesser> guessers;
void* faultHandler{};
std::wstring pairName(){
    const auto image=reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
    const auto header=reinterpret_cast<const IMAGE_NT_HEADERS*>(image+reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
    wchar_t name[64];
    swprintf_s(name,L"%08lx-%08lx-" PREVIEW_VERSION,header->FileHeader.TimeDateStamp,header->OptionalHeader.SizeOfImage);
    return name;
}
// Each time a user signs in, Windows counts on. A note from before tells nothing: shutting down may have ended the program.
std::wstring runName(){
    TOKEN_STATISTICS session{};
    DWORD n;
    GetTokenInformation(GetCurrentProcessToken(),TokenStatistics,&session,sizeof session,&n);
    return pairName()+L'-'+std::to_wstring(session.AuthenticationId.LowPart);
}
std::wstring note(const wchar_t* key){
    wchar_t text[1024]{};
    GetPrivateProfileStringW(L"DirectPreview",key,L"",text,1024,iniFile().c_str());
    return text;
}
bool setNote(const wchar_t* key,const wchar_t* text){return WritePrivateProfileStringW(L"DirectPreview",key,text,iniFile().c_str());}
std::wstring named(const std::vector<uint32_t>& functions){
    std::wstring text;
    wchar_t name[16];
    for(const auto function:functions){swprintf_s(name,L" %#x",function);text+=name;}
    return text;
}
// Where the function begins that has this address in it, even if the compiler has split it.
const void* functionAt(DWORD64 at){
    DWORD64 base{};
    auto f=RtlLookupFunctionEntry(at,&base,nullptr);
    while(f){
        const auto info=reinterpret_cast<BYTE*>(base+f->UnwindData);
        if(!(*info&32))return reinterpret_cast<const void*>(base+f->BeginAddress);
        f=reinterpret_cast<PRUNTIME_FUNCTION>(info+4+4*((info[2]+1)/2));
    }
    return nullptr;
}
LONG CALLBACK onFault(EXCEPTION_POINTERS* e){
    const auto code=e->ExceptionRecord->ExceptionCode;
    if(code!=EXCEPTION_ACCESS_VIOLATION && code!=EXCEPTION_ILLEGAL_INSTRUCTION && code!=EXCEPTION_PRIV_INSTRUCTION &&
       code!=EXCEPTION_INT_DIVIDE_BY_ZERO && code!=EXCEPTION_DATATYPE_MISALIGNMENT)return EXCEPTION_CONTINUE_SEARCH;
    void* frames[62];
    const auto n=CaptureStackBackTrace(0,62,frames,nullptr);
    for(const auto frame:std::span(frames,n)){ // from the failure outwards
        const auto f=functionAt(DWORD64(frame)-(frame!=e->ExceptionRecord->ExceptionAddress)); // the others come after a call
        const auto g=std::find_if(guessers.begin(),guessers.end(),[&](auto& g){return std::find(g.at.begin(),g.at.end(),f)!=g.at.end();});
        if(g==guessers.end())continue;
        setNote(suspects,(pairName()+g->functions).c_str());
        break;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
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
    const auto blamed=note(suspects);
    if(firstHere && blamed.starts_with(pair)){
        const auto before=note(refusals);
        setNote(refusals,((before.starts_with(pair)?before:pair)+blamed.substr(pair.size())).c_str());
        host::log(L"前回のエラーの途中で使っていた近い関数を、この AviUtl2 では使いません%ls",blamed.c_str()+pair.size());
    } else if(firstHere && note(guessing)==runName()){
        setNote(gaveUp,pair.c_str());
        host::log(L"近い関数を使った前回が正常に終了しなかったため、この AviUtl2 では使いません");
    }
    if(firstHere)for(const auto key:{guessing,suspects})if(!note(key).empty())setNote(key,nullptr);
    noGuesses=note(gaveUp)==pair;
    if(const auto text=note(refusals);text.starts_with(pair)){
        auto at=const_cast<wchar_t*>(text.c_str()+pair.size());
        while(const auto name=wcstoul(at,&at,16))notAgain.push_back(name);
    }
}
// False if similar functions are in use and that cannot be written down.
bool markGuesses(bool running){
    const bool marked=host::Build::functions(avihook::Match::similar).empty() || (firstHere && setNote(guessing,running?runName().c_str():nullptr));
    if(!running && faultHandler)RemoveVectoredExceptionHandler(std::exchange(faultHandler,nullptr));
    if(firstHere && !running)CloseHandle(std::exchange(firstHere,nullptr));
    return marked;
}
bool saveSettings(){
    bool saved=!iniFile().empty();
    eachSetting([&](auto& s){saved=saved && WritePrivateProfileStringW(L"DirectPreview",s.key,s.chosen?L"1":L"0",iniFile().c_str());});
    return saved;
}
}
