#pragma once
#include "state.h"
#include "sound.hooks.h"
namespace player {
// The host looks at its pictures on the UI thread, about 64 times a second. Each time it orders at most four pictures
// and four pieces of sound, and shows or drops at most four pictures. For one that is due soon it polls the clock for up
// to 16 ms while it holds the playback lock, which also keeps the render thread from queuing finished pictures.
// Have it look exactly when the next picture is due instead, or soon again when it has to catch up, and shrink the
// polling to 1 ms. In between the UI thread is free.
constexpr double usualWindow=0.016,shortWindow=0.001;
HANDLE lookTimer{}; // makes the host look
constexpr int lookPeriod=15; // ms. The host asks for 12, and gets 15.6 from its own timer.
preview::StartGate startGate;
std::atomic<bool> yieldWait{true};
bool setPollWindow(double from,double to){
    auto& value=pollWindow();
    DWORD old{};
    if(value!=from || !VirtualProtect(&value,sizeof value,PAGE_READWRITE,&old))return false;
    value=to;
    VirtualProtect(&value,sizeof value,old,&old);
    return true;
}
void setWait(bool on){
    yieldWait=on;
    if(!added)return;
    if(on)setPollWindow(usualWindow,shortWindow);
    else setPollWindow(shortWindow,usualWindow);
}
// Null before Windows 10 1803.
HANDLE fineTimer(){return CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);}
// A playback starts its timer. The host makes one and keeps it to the end; put ours in its place.
void setTimer(HANDLE* timer,int period){
    if(_ReturnAddress()==startsTimer()){
        if(*timer!=lookTimer)CloseHandle(std::exchange(*timer,lookTimer));
        period=lookPeriod;
        startGate={};
    }
    original::setTimer(timer,period);
}
double playClock(Player* player){
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return double(now.QuadPart-player->begun())/double(player->ticks())*player->speed();
}
// Seconds until the next queued picture is due, if there is one.
std::optional<double> untilNext(Player* player){
    if(lock(&player->mutex()))return {};
    std::optional<double> left;
    const auto index=player->next();
    const double speed=player->speed();
    if(speed>0 && player->queued()>index){
        const auto slot=(player->first()+index)&(player->room()-1);
        const auto frame=*player->blocks()[slot];
        const auto scene=player->scene();
        left=(double(scene->scale())*frame/scene->rate()-playClock(player))/speed;
    }
    unlock(&player->mutex());
    return left;
}
void updateVideo(Player* player){
    const auto playing=[&]{return yieldWait && player->playing();};
    if(preview::timeline.on)preview::timeline.add("update_begin",int(player->queued()),playClock(player));
    double start=0;
    bool held=false;
    if(playing()){
        const double clock=playClock(player);
        start=player->start();
        held=startGate.hold(clock,start);
        if(held)player->start()=clock;
    }
    original::updateVideo(player);
    if(held)player->start()=start;
    if(preview::timeline.on)preview::timeline.add("update_end",int(player->queued()));
    if(!playing())return;
    LARGE_INTEGER due;
    due.QuadPart=-int64_t(preview::nextLook(untilNext(player),lookPeriod/1000.)*1e7);
    SetWaitableTimer(lookTimer,&due,lookPeriod,nullptr,nullptr,FALSE);
}
}
