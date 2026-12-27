#pragma once
#include "state.h"
namespace {
// The host shows each picture on time by polling the clock on the UI thread for up to 16 ms while it
// holds the playback lock, which also keeps the render thread from queuing finished pictures.
// Shrink that window to 1 ms and sleep through the rest without the lock.
constexpr double pollWindow=0.016,shortWindow=0.001;
using Player=host::Layout<See<0x28ba70,0x278>,See<0x28ba70,0x368>,See<0x28ba70,0x3a8>,See<0x28ba70,0x4a0>,See<0x28ba70,0x4a8>,
    See<0x28ba70,0x4b0>,See<0x28ba70,0x4c0>,See<0x28ba70,0x4e0>,See<0x28ba70,0x538>>; // 0x4c0: a std::deque with its size at 0x4e0
using Scene=host::Layout<See<0x28ba70,0x94>,See<0x28ba70,0x98>>;
using UpdateVideo=void(*)(BYTE*);
UpdateVideo updateOriginal{};
HANDLE waitTimer{};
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
// Seconds until the next queued picture is due, or a negative value without one.
double untilNext(BYTE* player){
    if(!field<BYTE>(player,Player::at<0x3a8>()))return -1;
    auto lock=reinterpret_cast<int(*)(void*)>(host::at<0x2df918>());
    auto unlock=reinterpret_cast<int(*)(void*)>(host::at<0x2df920>());
    if(lock(player+Player::at<0x278>()))return -1;
    double left=-1;
    const auto index=field<UINT>(player,Player::at<0x538>());
    if(field<uint64_t>(player,Player::at<0x4e0>())>index){
        const auto slot=(field<uint64_t>(player,Player::at<0x4d8>())+index)&(field<uint64_t>(player,Player::at<0x4d0>())-1);
        const auto frame=field<int>(field<BYTE**>(player,Player::at<0x4c8>())[slot]);
        const auto scene=field<BYTE*>(player,Player::at<0x368>());
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const double speed=field<double>(player,Player::at<0x4b0>());
        const double clock=double(now.QuadPart-field<int64_t>(player,Player::at<0x4a0>()))/double(field<int64_t>(player,Player::at<0x4a8>()))*speed;
        const double due=double(field<int>(scene,Scene::at<0x98>()))*frame/field<int>(scene,Scene::at<0x94>());
        if(speed>0 && due-clock<=pollWindow)left=(due-clock)/speed;
    }
    unlock(player+Player::at<0x278>());
    return left;
}
void updateVideo(BYTE* player){
    // Like the host, show at most a few pictures before going back to the message loop.
    for(int waits=0;;++waits){
        if(preview::timeline.on){ // the pictures in the queue and the playback clock in seconds
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            preview::timeline.add("update_begin",int(field<uint64_t>(player,Player::at<0x4e0>())),
                double(now.QuadPart-field<int64_t>(player,Player::at<0x4a0>()))/double(field<int64_t>(player,Player::at<0x4a8>()))*field<double>(player,Player::at<0x4b0>()));
        }
        updateOriginal(player);
        if(preview::timeline.on)preview::timeline.add("update_end",int(field<uint64_t>(player,Player::at<0x4e0>())));
        const double left=yieldWait && waits<4?untilNext(player):-1;
        if(!(left>shortWindow/2))return;
        LARGE_INTEGER due;
        due.QuadPart=-int64_t((left-shortWindow/2)*1e7);
        if(SetWaitableTimerEx(waitTimer,&due,0,nullptr,nullptr,nullptr,0))WaitForSingleObject(waitTimer,200);
    }
}
}
