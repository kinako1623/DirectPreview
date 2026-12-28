#pragma once
#include "state.h"
namespace {
// The host looks at its pictures on the UI thread, about 64 times a second. Each time it orders at most four pictures
// and four pieces of sound, and shows or drops at most four pictures. For one that is due soon it polls the clock for up
// to 16 ms while it holds the playback lock, which also keeps the render thread from queuing finished pictures.
// Have it look exactly when the next picture is due instead, or soon again when it has to catch up, and shrink the
// polling to 1 ms. In between the UI thread is free.
constexpr double pollWindow=0.016,shortWindow=0.001;
using Player=host::Layout<See<0x28ba70,0x278>,See<0x28ba70,0x368>,See<0x28b6f0,0x388>,See<0x28ba70,0x3a8>,See<0x28ba70,0x4a0>,See<0x28ba70,0x4a8>,
    See<0x28ba70,0x4b0>,See<0x28ba70,0x4c0>,See<0x28ba70,0x4e0>,See<0x28ba70,0x538>>; // 0x4c0: a std::deque with its size at 0x4e0
using Scene=host::Layout<See<0x28ba70,0x94>,See<0x28ba70,0x98>>;
using UpdateVideo=void(*)(BYTE*);
UpdateVideo updateOriginal{};
using SetTimerEvery=void(*)(HANDLE*,int);
SetTimerEvery timerOriginal{};
HANDLE lookTimer{}; // makes the host look
constexpr int lookPeriod=15; // ms. The host asks for 12, and gets 15.6 from its own timer.
preview::StartGate startGate;
std::atomic<bool> yieldWait{true};
bool setPollWindow(double from,double to){
    auto value=const_cast<uint8_t*>(host::at<0x4c6f98>());
    DWORD old{};
    if(memcmp(value,&from,sizeof from) || !VirtualProtect(value,sizeof to,PAGE_READWRITE,&old))return false;
    memcpy(value,&to,sizeof to);
    VirtualProtect(value,sizeof to,old,&old);
    return true;
}
void setWait(bool on){
    yieldWait=on;
    if(!updateOriginal)return;
    if(on)setPollWindow(pollWindow,shortWindow);
    else setPollWindow(shortWindow,pollWindow);
}
// Null before Windows 10 1803.
HANDLE fineTimer(){return CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);}
// A playback starts its timer. The host makes one and keeps it to the end; put ours in its place.
void setTimer(HANDLE* timer,int period){
    if(_ReturnAddress()==host::at<0x28afac>()){
        if(*timer!=lookTimer)CloseHandle(std::exchange(*timer,lookTimer));
        period=lookPeriod;
        startGate={};
    }
    timerOriginal(timer,period);
}
double playClock(BYTE* player){
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return double(now.QuadPart-field<int64_t>(player,Player::at<0x4a0>()))/double(field<int64_t>(player,Player::at<0x4a8>()))*
        field<double>(player,Player::at<0x4b0>());
}
// Seconds until the next queued picture is due, if there is one.
std::optional<double> untilNext(BYTE* player){
    auto lock=reinterpret_cast<int(*)(void*)>(host::at<0x2df918>());
    auto unlock=reinterpret_cast<int(*)(void*)>(host::at<0x2df920>());
    if(lock(player+Player::at<0x278>()))return {};
    std::optional<double> left;
    const auto index=field<UINT>(player,Player::at<0x538>());
    const double speed=field<double>(player,Player::at<0x4b0>());
    if(speed>0 && field<uint64_t>(player,Player::at<0x4e0>())>index){
        const auto slot=(field<uint64_t>(player,Player::at<0x4d8>())+index)&(field<uint64_t>(player,Player::at<0x4d0>())-1);
        const auto frame=field<int>(field<BYTE**>(player,Player::at<0x4c8>())[slot]);
        const auto scene=field<BYTE*>(player,Player::at<0x368>());
        left=(double(field<int>(scene,Scene::at<0x98>()))*frame/field<int>(scene,Scene::at<0x94>())-playClock(player))/speed;
    }
    unlock(player+Player::at<0x278>());
    return left;
}
void updateVideo(BYTE* player){
    const auto playing=[&]{return yieldWait && field<BYTE>(player,Player::at<0x3a8>());};
    if(preview::timeline.on)preview::timeline.add("update_begin",int(field<uint64_t>(player,Player::at<0x4e0>())),playClock(player));
    double start=0;
    bool held=false;
    if(playing()){
        const double clock=playClock(player);
        start=field<double>(player,Player::at<0x388>());
        held=startGate.hold(clock,start);
        if(held)memcpy(player+Player::at<0x388>(),&clock,sizeof clock);
    }
    updateOriginal(player);
    if(held)memcpy(player+Player::at<0x388>(),&start,sizeof start);
    if(preview::timeline.on)preview::timeline.add("update_end",int(field<uint64_t>(player,Player::at<0x4e0>())));
    if(!playing())return;
    LARGE_INTEGER due;
    due.QuadPart=-int64_t(preview::nextLook(untilNext(player),lookPeriod/1000.)*1e7);
    SetWaitableTimer(lookTimer,&due,lookPeriod,nullptr,nullptr,FALSE);
}
}
