#pragma once
#include "show_time.h"
namespace player {
// XAudio2 takes at most 64 buffers, and the host fills each with the sound of one picture: 1.07 seconds at 60 fps, but
// only 0.27 at 240. Nobody but the UI thread refills them, so the sound breaks off when that is held up for longer.
// Join the pieces that lie ready, which makes 64 buffers last for two seconds.
void freeSound(Memory* piece){
    if(piece->data())freeAligned(piece->data());
    freeSized(piece,0x10);
}
struct SoundPieces {
    size_t wanted;
    Voice* voice{};
    std::vector<Memory*> pieces;
    ~SoundPieces(){for(auto piece:pieces)freeSound(piece);}
    void send(){
        if(pieces.empty())return;
        auto whole=pieces.front();
        if(pieces.size()>1){
            UINT bytes=0;
            for(auto piece:pieces)bytes+=piece->used();
            whole=static_cast<Memory*>(alloc(0x10));
            memset(whole,0,0x10);
            resize(whole,(bytes+31)&~31u);
            whole->used()=bytes;
            auto to=static_cast<BYTE*>(whole->data());
            for(auto piece:pieces){
                memcpy(to,piece->data(),piece->used());
                to+=piece->used();
                freeSound(piece);
            }
        }
        pieces.clear();
        original::queueSound(voice,&whole);
    }
};
thread_local SoundPieces* joining=nullptr;
void queueSound(Voice* voice,Memory** piece){
    if(!joining)return original::queueSound(voice,piece);
    joining->voice=voice;
    joining->pieces.push_back(std::exchange(*piece,nullptr));
    if(joining->pieces.size()>=joining->wanted)joining->send();
}
// When a playback starts over the host drops its sound and counts from zero, but XAudio2 holds the buffers for up to 10 ms
// more. New ones by then can make more than 64, which ends the program. Looking more often than the host does needs this.
bool dropping(Player* player){
    const auto voice=player->voice();
    const auto source=voice->source();
    if(!source)return false;
    XAUDIO2_VOICE_STATE state{};
    source->GetState(&state,XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return state.BuffersQueued>voice->queued();
}
void updateSound(Player* player){
    if(!player->playing())return original::updateSound(player);
    // Order sound all the same, or the playback starts without any. The next look queues it.
    if(dropping(player))return orderSound(player);
    if(!yieldWait)return original::updateSound(player);
    SoundPieces pieces{preview::soundPieces(double(player->scene()->rate())/player->scene()->scale(),player->speed())};
    {
        struct Restore { ~Restore(){joining=nullptr;} } restore;
        joining=&pieces;
        original::updateSound(player);
    }
    // The host stops at 64 buffers. Where pieces are left over it ran out of them first, so there is room for one more.
    pieces.send();
}
bool install(avihook::Group& group,const nsb::Image& disk){return hasAll(disk) && (lookTimer=fineTimer()) && add(group,disk);}
Setting settings[]{{IDC_YIELD,L"YieldWait",{{"wait",&yieldWait}},[]{return added;}}};
const Feature feature{.add=install,.settings=settings,.changed=[]{setWait(yieldWait);},.closing=[]{setWait(false);}};
}
