#pragma once
#include "media.h"
#include "show_time.h"
#include <xaudio2.h>
namespace {
// XAudio2 takes at most 64 buffers, and the host fills each with the sound of one picture: 1.07 seconds at 60 fps, but
// only 0.27 at 240. Nobody but the UI thread refills them, so the sound breaks off when that is held up for longer.
// Join the pieces that lie ready, which makes 64 buffers last for two seconds.
using UpdateSound=void(*)(BYTE*);
UpdateSound soundOriginal{};
using QueueSound=void(*)(void*,Memory**); // frees the piece once it is played
QueueSound queueSoundOriginal{};
void freeSound(Memory* piece){
    if(piece->data())reinterpret_cast<void(*)(void*)>(host::at<0x2f98b0>())(piece->data());
    reinterpret_cast<void(*)(void*,size_t)>(host::at<0x2eb490>())(piece,0x10);
}
struct SoundPieces {
    size_t wanted;
    void* voice{};
    std::vector<Memory*> pieces;
    ~SoundPieces(){for(auto piece:pieces)freeSound(piece);}
    void send(){
        if(pieces.empty())return;
        auto whole=pieces.front();
        if(pieces.size()>1){
            UINT bytes=0;
            for(auto piece:pieces)bytes+=piece->used();
            whole=static_cast<Memory*>(hostAlloc(0x10));
            memset(whole,0,0x10);
            reinterpret_cast<void(*)(Memory*,UINT)>(host::at<0x2b300>())(whole,(bytes+31)&~31u);
            whole->used()=bytes;
            auto to=static_cast<BYTE*>(whole->data());
            for(auto piece:pieces){
                memcpy(to,piece->data(),piece->used());
                to+=piece->used();
                freeSound(piece);
            }
        }
        pieces.clear();
        queueSoundOriginal(voice,&whole);
    }
};
thread_local SoundPieces* joining=nullptr;
void queueSound(void* voice,Memory** piece){
    if(!joining)return queueSoundOriginal(voice,piece);
    joining->voice=voice;
    joining->pieces.push_back(std::exchange(*piece,nullptr));
    if(joining->pieces.size()>=joining->wanted)joining->send();
}
// When a playback starts over the host drops its sound and counts from zero, but XAudio2 holds the buffers for up to 10 ms
// more. New ones by then can make more than 64, which ends the program. Looking more often than the host does needs this.
using Voice=host::Layout<See<0x28c170,0x10,1>,See<0x2077e0,0x20>,See<0x2077e0,0x70>>;
bool dropping(BYTE* player){
    const auto voice=field<BYTE*>(player,Voice::at<0x10>());
    const auto source=field<IXAudio2SourceVoice*>(voice,Voice::at<0x70>());
    if(!source)return false;
    XAUDIO2_VOICE_STATE state{};
    source->GetState(&state,XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return state.BuffersQueued>field<uint64_t>(voice,Voice::at<0x20>());
}
void updateSound(BYTE* player){
    if(!field<BYTE>(player,Player::at<0x3a8>()))return soundOriginal(player);
    // Order sound all the same, or the playback starts without any. The next look queues it.
    if(dropping(player))return reinterpret_cast<UpdateSound>(host::at<0x28bec0>())(player);
    if(!yieldWait)return soundOriginal(player);
    const auto scene=field<BYTE*>(player,Player::at<0x368>());
    SoundPieces pieces{preview::soundPieces(double(field<int>(scene,Scene::at<0x94>()))/field<int>(scene,Scene::at<0x98>()),
        field<double>(player,Player::at<0x4b0>()))};
    {
        struct Restore { ~Restore(){joining=nullptr;} } restore;
        joining=&pieces;
        soundOriginal(player);
    }
    // The host stops at 64 buffers. Where pieces are left over it ran out of them first, so there is room for one more.
    pieces.send();
}
}
