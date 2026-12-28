#pragma once
#include "shapes.h"
#include "texts.h"
#include "control_codes.h"
#include "media.h"
#include "model_files.h"
#include "copies.h"
#include "script_shaders.h"
#include "script_reuse.h"
#include "texture_store.h"
#include "vertices.h"
#include "sound.h"
#include "playback.h"
#include "log.h"
namespace {
// The benchmark comes first: it switches the others before a playback, and writes down their counts before they clear them.
std::span<const Feature* const> features(){
    static constexpr const Feature* all[]{&measure::feature,&display::feature,&shapes::feature,&texts::feature,&patterns::feature,&tags::feature,
        &movies::feature,&reads::feature,&blocks::feature,&stills::feature,&models::feature,&drawing::feature,&buffers::feature,&sizes::feature,
        &lending::feature,&shaders::feature,&vertices::feature,&player::feature,&scripts::feature};
    return all;
}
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
    const auto disk=nsb::Image::fromFile(hostFile().c_str());
    if(!disk)return false;
    host::Build::find(*disk,noGuesses);
    logChanges();
    markGuesses(true);
    // Each part is left out if the host has changed in a place that it uses or another plugin has patched it there. The
    // others go on without it.
    auto g=std::make_unique<avihook::Group>();
    for(const auto part:features())if(part->add)part->add(*g,*disk);
    if(!g->empty())g->enable();
    hooks=g.release();
    for(const auto part:features())if(part->enabled)part->enabled();
    return true;
} catch(...){return false;}
void onState(void*) {
    const auto state=editor->get_edit_state();
    const bool playing=state==EDIT_HANDLE::EDIT_STATE_PLAY;
    EDIT_INFO info{};
    if(playing && !csv.empty())editor->get_edit_info(&info,sizeof info);
    std::scoped_lock lock(gate,figureGate);
    if(playing)frameMs=info.rate>0?1000.*info.scale/info.rate:0;
    else watching=false;
    for(const auto part:features())if(part->turn)part->turn(playing,state==EDIT_HANDLE::EDIT_STATE_EDIT);
    if(playing)watching=true;
}
void uninstall(){
    for(const auto part:features())if(part->closing)part->closing();
    if(hooks && hooks->close()){delete hooks;hooks=nullptr;}
    for(const auto part:features())if(part->closed)part->closed();
}
}
