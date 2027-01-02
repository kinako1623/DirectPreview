#include "settings_window.h"
#ifdef PREVIEW_BENCH
#include "bench.h"
#endif
// The parent of a setting comes before it, because the settings window enables them in this order.
std::span<const Feature* const> features(){
    static constexpr const Feature* all[]{&display::feature,&shapes::feature,&texts::feature,&patterns::feature,&tags::feature,
        &movies::feature,&reads::feature,&blocks::feature,&stills::feature,&models::feature,&blending::feature,&buffers::feature,&sizes::feature,
        &lending::feature,&shaders::feature,&vertices::feature,&player::feature,&scene::feature,&scripts::feature};
    return all;
}
namespace {
// Tells what an update of AviUtl2 has changed, for a report from somebody whose version we have not seen.
void logChanges(){
    const auto list=[](avihook::Match how){return named(host::Build::functions(how));};
    const auto moved=list(avihook::Match::loose),guessed=list(avihook::Match::similar),missing=list(avihook::Match::none);
    if(!moved.empty())host::log(L"構造体が変わったため位置を読み直した関数%ls",moved.c_str());
    if(!guessed.empty())host::log(L"寛容モードで、近いものを使った関数%ls",guessed.c_str());
    if(!missing.empty())host::log(L"見つからない関数%ls。これを使う機能は働きません",missing.c_str());
}
bool install() try {
    const auto disk=nsb::Image::fromFile(hostFile().c_str());
    if(!disk)return false;
    host::Build::find(*disk,noGuesses,notAgain);
    if(!markGuesses(true)){ // a wrong one would end every run in the same way
        host::log(L"異常終了を記録できないため、近い関数を使いません");
        host::Build::find(*disk,true);
    }
    logChanges();
    // Each part is left out if the host has changed in a place that it uses or another plugin has patched it there. The
    // others go on without it.
    auto g=std::make_unique<avihook::Group>();
    for(const auto part:features())if(part->add){
        const auto before=g->hooked().size();
        host::Build::guessesUsed();
        part->add(*g,*disk);
        if(const auto guesses=host::Build::guessesUsed();!guesses.empty()){
            Guesser feature{{},named(guesses)};
            const auto now=g->hooked();
            for(auto i=before;i<now.size();i++){
                const auto [theirs,ours]=now[i];
                feature.at.push_back(ours);
                // A hook that ends with a jump to this one is not on the stack any more.
                for(const auto name:guesses)if(host::Build::body(name).data()==theirs)guessers.push_back({{theirs},named({name})});
            }
            guessers.push_back(std::move(feature));
        }
    }
    if(firstHere && !guessers.empty())faultHandler=AddVectoredExceptionHandler(0,onFault);
    if(!g->empty())g->enable();
    hooks=g.release();
    BENCH(measure::prepare();)
    return true;
} catch(...){return false;}
std::atomic<bool> gone{false};
void finish(bool editing){
    watching=false;
    for(const auto part:features())if(part->turn)part->turn(false,editing);
    const bool shown=display::ended.stats.requests;
    if(shown)previous={display::ended,drawing::ended};
    BENCH(if(!measure::csv.empty())measure::save(shown?&previous:nullptr);)
}
// The host calls this on a thread of its own, some time after the change, and once for an end and a start in a row.
void onState(void*) {
    BENCH(
        EDIT_INFO info{};
        if(!measure::csv.empty() && !gone)editor->get_edit_info(&info,sizeof info); // takes a lock of the host, so before ours
    )
    std::lock_guard lock(turning);
    if(gone)return; // the host drops what get_edit_state() reads before it ends this thread
    const auto state=editor->get_edit_state();
    const bool saving=state==EDIT_HANDLE::EDIT_STATE_SAVE && exports;
    if(state!=EDIT_HANDLE::EDIT_STATE_PLAY && !saving)return finish(state==EDIT_HANDLE::EDIT_STATE_EDIT);
    BENCH(if(!measure::csv.empty())measure::start(info.rate>0?1000.*info.scale/info.rate:0);)
    for(const auto part:features())if(part->turn)part->turn(true,false);
    watching=true;
}
void uninstall(){
    std::lock_guard lock(turning);
    if(hooks)finish(true); // what a late onState() would do, while the hooks are in place: memory goes back through one of them
    gone=true;
    // Other threads may still read movies, which goes through our hooks.
    if(hooks && hooks->close(true)){delete hooks;hooks=nullptr;}
    for(const auto part:features())if(part->closed)part->closed();
}
}
EXTERN_C __declspec(dllexport) DWORD RequiredVersion(){return 2012100;}
EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(){
    static COMMON_PLUGIN_TABLE info{L"DirectPreview",L"DirectPreview " PREVIEW_VERSION L" プレビュー再生の高速化"};
    return &info;
}
EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* handle){host::logger=handle;}
EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host){
    // The thread that calls onState() may still be waiting in it when the host lets go of this module.
    HMODULE pin{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&RegisterPlugin),&pin);
    editor=host->create_edit_handle();
    loadSettings();
    const bool installed=editor && install();
    applyOptions();
    if(installed)host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_STATE,nullptr,onState);
    host->register_config_menu(L"DirectPreview",openSettings);
}
EXTERN_C __declspec(dllexport) void UninitializePlugin(){
    uninstall(); // which calls functions of the host
    markGuesses(false);
}
