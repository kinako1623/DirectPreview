#include "settings_window.h"
#include "log.h"
EXTERN_C __declspec(dllexport) DWORD RequiredVersion(){return 2012100;}
EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(){
    static COMMON_PLUGIN_TABLE info{L"PreviewDirect",L"PreviewDirect " PREVIEW_VERSION L" プレビュー再生と入れ子シーンの高速化"};
    return &info;
}
EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* handle){nsb::logger=handle;}
EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host){
    editor=host->create_edit_handle();
    loadSettings();
    startNested(); // before the hooks below: it reads the host as built
    const bool installed=editor && install();
    applyOptions();
    if(installed)host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_STATE,nullptr,onState);
    host->register_config_menu(L"PreviewDirect",openSettings);
}
EXTERN_C __declspec(dllexport) void UninitializePlugin(){
    markGuesses(false);
    if(player::added)player::setPollWindow(player::shortWindow,player::usualWindow);
    if(nestedOff.empty())nsb::logFallbacks();
    scriptsJit::remove();scriptsLua::remove();
    if(hooks && hooks->close()){delete hooks;hooks=nullptr;}
    models::files.clear(true);
    {std::lock_guard hold(reads::lastRead.lock);reads::lastRead.picture.reset();}
    if(!hooks){display::gpuClock.reset();screen.close();display::color.reset();queue={};painter={};textPainter={};}
}
