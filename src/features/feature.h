#pragma once
#include "hooks.h"
#include "settings.h"
#include <atomic>
#include <span>
// What a part of the plugin says about itself. It stands behind its hooks. app/plugin.cpp lists the
// parts and calls them in that order.
struct Switch { const char* key; std::atomic<bool>* on; }; // key: in PreviewBench.flag
struct Setting {
    int id;             // its checkbox, and the text in settings.rc that explains it
    const wchar_t* key; // in PreviewDirect.ini
    Switch switches[2];
    bool(*found)();     // the host has the code as we know it and nobody else changed it
    int parent=0;       // works only together with this one, which comes before it
    bool chosen=true;
};
struct Feature {
    bool(*add)(avihook::Group&,const nsb::Image&)=nullptr;
    std::span<Setting> settings{};
    void(*changed)()=nullptr;                       // the switches have been set
    void(*turn)(bool playing,bool editing)=nullptr; // neither: the host saves a video
    void(*closed)()=nullptr;                        // the hooks have been taken away, if they could be
};
