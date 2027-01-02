#include "display.h"
#include "host.h"
#include "playback.h"
#include "display.hooks.h"
#include <intrin.h>
#include <mutex>
#include <optional>
namespace player { bool looksOften(); } // whether updateVideo() sets the timer
namespace display {
struct Layout {
    HWND window;
    preview::Rect box;
    int zoom;
    bool valid() const {
        RECT r{};
        return window && GetWindowThreadProcessId(window,nullptr)==GetCurrentThreadId() &&
            zoom==0 && GetClientRect(window,&r) && box.x>=0 && box.y>=0 && box.w>0 && box.h>0 &&
            box.w<=r.right && box.h<=r.bottom && box.x<=r.right-box.w && box.y<=r.bottom-box.h;
    }
};
Layout layout(display::Panel* target) {
    auto p=reinterpret_cast<const unsigned char*>(target);
    Layout v{};
    // Layout::valid() finds out if these two have moved.
    memcpy(&v.window,p+0x38,sizeof(HWND));
    memcpy(&v.box,p+0x50,sizeof(v.box));
    v.zoom=target->zoom()?*target->zoom():-1;
    return v;
}
BENCH(using preview::trial;)
Picture& shownPicture(void* image){return static_cast<Shown*>(image)->picture();}
bool matchesPicture(void* image,UINT w,UINT h){
    const auto& p=shownPicture(image);
    return p.w()==w && p.h()==h && p.stride()>=w*4 && p.format()==DXGI_FORMAT_R8G8B8A8_UNORM && p.data();
}
struct MappedPicture {
    Picture* view{};
    UINT stride{};
    preview::ComPtr<ID3D11DeviceContext> context;
    preview::ComPtr<ID3D11Texture2D> staging;
    bool open(preview::Queue& queue,void* image,preview::Frame& f){
        auto& p=shownPicture(image);
        if(p.data() || p.w() || p.h() || p.format()!=DXGI_FORMAT_R8G8B8A8_UNORM)return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(!queue.mapOriginal(f,m))return false;
        context=queue.screen;staging=queue.staging;
        // Borrow only the pixel view during the synchronous bitmap upload. Keep the host's mutex.
        view=&p;stride=p.stride();
        p.w()=f.w;p.h()=f.h;p.stride()=m.RowPitch;p.data()=m.pData;
        f.key=nullptr;
        return true;
    }
    ~MappedPicture(){
        if(view){
            view->w()=view->h()=0;view->stride()=stride;view->data()=nullptr;
            context->Unmap(staging.Get(),0);
        }
    }
};
// Mirror the RGBA8 destination used by the checked host build. The shader and
// viewport setup stay in AviUtl2, only its staging texture and Map are omitted.
struct alignas(32) ColorTarget {
    BYTE memory[0x400]{}; // 208 bytes when last seen
    Target* operator->(){return reinterpret_cast<Target*>(memory);}
    ColorTarget(void* service){
        auto& t=*this;
        t->service()=service;t->format()=DXGI_FORMAT_R8G8B8A8_UNORM;t->samples()=1;
    }
    ~ColorTarget(){dropColorTarget(memory);}
};
#ifdef PREVIEW_BENCH
// Off by default: GPU time of the color pass and the copy or scale into the queue. With these
// queries in flight the NVIDIA driver keeps what every draw frees, about 1 KB each, up to a gigabyte.
struct GpuClock {
    preview::ComPtr<ID3D11Query> q[8][3];
    preview::ComPtr<ID3D11DeviceContext> dc;
    int head=0,pending=0;
    bool open=false;
    void poll(Counts& stats){
        while(pending){
            auto& s=q[head];
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT f{};
            UINT64 a{},b{};
            constexpr UINT flag=D3D11_ASYNC_GETDATA_DONOTFLUSH;
            if(dc->GetData(s[0].Get(),&f,sizeof f,flag)!=S_OK || dc->GetData(s[1].Get(),&a,sizeof a,flag)!=S_OK ||
               dc->GetData(s[2].Get(),&b,sizeof b,flag)!=S_OK)return;
            if(!f.Disjoint && f.Frequency && b>=a){stats.gpuMs+=double(b-a)*1000/f.Frequency;++stats.gpuFrames;}
            head=(head+1)%8;--pending;
        }
    }
    void begin(ID3D11Device* dev,ID3D11DeviceContext* ctx,Counts& stats){
        if(!dc){
            for(auto& s:q){
                D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
                if(FAILED(dev->CreateQuery(&d,&s[0])))return;
                d.Query=D3D11_QUERY_TIMESTAMP;
                if(FAILED(dev->CreateQuery(&d,&s[1])) || FAILED(dev->CreateQuery(&d,&s[2])))return;
            }
            dc=ctx;
        }
        poll(stats);
        if(pending==8)return;
        auto& s=q[(head+pending)%8];
        dc->Begin(s[0].Get());dc->End(s[1].Get());
        open=true;
    }
    void end(){
        if(!open)return;
        auto& s=q[(head+pending)%8];
        dc->End(s[2].Get());dc->End(s[0].Get());
        // ReleaseSync already submitted the work; submit the closing stamp with it, not with the next frame.
        dc->Flush();
        ++pending;open=false;
    }
};
#endif
// What lasts for one playback. A new object ends the old one: its members go from the last to the first, so the clock and
// the window go before the queue, whose context still has the picture of the window set.
struct Playback {
    preview::Queue queue;
    preview::LastView target; // the host's
    std::optional<ColorTarget> color;
    preview::Screen screen;
    Counts stats;
    int kind=0;             // of its player: the host plays the project and a scene in panels of their own
    bool layoutKnown=false; // the panel has shown a picture, so seen is about this playback
    bool preload=false;
    int failure=0;          // why the rest of it goes without us
    // A busy GPU can miss one deadline. Leave the GPU path only after three failures in a row.
    int sendFailures=0,drawFailures=0;
    BENCH(std::optional<GpuClock> gpuClock;)
};
static_assert(offsetof(Playback,queue)<offsetof(Playback,screen));
// The panel that was the last to show a picture. The next playback starts with it, so that its first pictures are small.
struct Seen { Panel* panel{}; int kind=0; Layout layout{}; bool valid=false; };

std::mutex gate; // for these two. The host calls us on its UI thread, on the thread that draws and on the one for events
std::optional<Playback> play{std::in_place}; // never empty
Seen seen;
// Of one call of queuePicture(), on the thread that draws.
struct { int kind=0; bool again=false; preview::Mark earlier; } current; // again: the host keeps the picture for the next round and needs its pixels
Ended ended;

bool persistent(int& count){return ++count>=3 BENCH(|| !trial.recover);}
// Its size and zoom may have changed while stopped, and a fixed zoom can't show small frames, so read them again.
bool fitted(){
    if(play->layoutKnown)return seen.valid;
    if(BENCH(!trial.seed ||) !seen.valid || current.kind!=seen.kind || !IsWindow(seen.layout.window))return false;
    const auto fresh=layout(seen.panel);
    if(fresh.window!=seen.layout.window || fresh.zoom!=0)return false;
    seen.layout.box=fresh.box;
    return true;
}
bool send(void* out,Target* src) {
    using namespace preview;
    auto& [queue,target,color,screen,stats,kind,layoutKnown,preload,failure,sendFailures,drawFailures BENCH(,gpuClock)]=*play;
    if(!src->texture())return false;
    UINT w=src->w(),h=src->h();
    ComPtr<ID3D11Device> device;
    src->texture()->GetDevice(&device);
    D3D11_TEXTURE2D_DESC d{};
    src->texture()->GetDesc(&d);
    if(d.SampleDesc.Count!=1 || d.ArraySize!=1 || d.Width!=w || d.Height!=h)return false;
    const auto original=target.get(device.Get(),src->texture());
    if(!original)return false;
    const bool fits=fitted();
    if(!queue.init(device.Get(),w,h,fits?seen.layout.box:Rect{}))return false;
    auto frame=queue.claim();
    if(!frame)return false;
    BENCH(stats.format=d.Format;)
    if(!queue.acquire(frame))return false;
    BENCH(if(trial.clock){
        if(!gpuClock)gpuClock.emplace();
        gpuClock->begin(device.Get(),queue.encoder.Get(),stats);
    })
    // The color pass and queue copy share one immediate context, so the next pass can reuse the target.
    if(!color || (*color)->service()!=src->service() || (*color)->w()!=w || (*color)->h()!=h){
        auto& buffer=color.emplace(src->service());
        makeColorTarget(buffer.memory,w,h);
        if(!buffer->texture()){color.reset();BENCH(if(gpuClock)gpuClock->end();)*frame={};return false;}
    }
    const auto shader=&(*static_cast<ColorService**>(out))->shader();
    convertColor(shader,color->memory,original,0);
    const bool pushed=queue.push(frame,out,(*color)->texture());
    BENCH(if(gpuClock)gpuClock->end();)
    if(!pushed)return false;
    if(fits){
        BENCH(if(stats.storedW && (stats.storedW!=frame->w || stats.storedH!=frame->h))++stats.resizes;)
        stats.storedW=frame->w;stats.storedH=frame->h;
        BENCH(if(frame->w<w || frame->h<h)++stats.scaled;)
        BENCH(if(!layoutKnown)++stats.seeded;)
    }
    return true;
}
// Reading a picture back made the host wait for the GPU. Without that the render thread can get tens of frames ahead
// of a busy GPU. Presenting then waits for all of them, and by that time the host drops the queued frames as late.
// Stay one frame ahead: waiting for every frame would keep the CPU and the GPU from working at the same time.
std::atomic<bool> pace{true};
// The host reads a picture under its playback lock, which the UI thread needs as well, so wait once it is released.
void queuePicture(Player** self,int number,Target* src){
    current={(*self)->kind(),(*self)->again(),{}};
    original::queuePicture(self,number,src);
    std::exchange(current.earlier,{}).wait();
}
BENCH(int frameNumber(const void* image){int n;memcpy(&n,static_cast<const BYTE*>(image)-8,sizeof n);return n;})
uintptr_t readFrame(void* out,Target* src) {
    if(_ReturnAddress()!=readForPlayback() || !src)return original::readFrame(out,src);
    BENCH(
        const auto start=Clock::now();
        const auto c0=preview::threadCycles();
        const int number=preview::timeline.on?frameNumber(out):-1;
        preview::timeline.add("read_begin",number);
        preview::commands.frame();
    )
    bool gpu=false;
    {
        std::lock_guard lock(gate);
        auto& p=*play;
        p.kind=current.kind;
        p.queue.forget(out);
        if(direct && !current.again BENCH(&& !trial.verify) && (fitted() || (!p.layoutKnown && p.preload)) && !p.failure){
            try{gpu=send(out,src);}catch(...){gpu=false;}
            if(gpu){
                p.sendFailures=0;
                if(pace)current.earlier=p.queue.before(1);
                BENCH(preview::timeline.follow(p.queue.fence.Get(),p.queue.pushed,number);)
            }
            else if(fitted() && !p.queue.full && persistent(p.sendFailures))p.failure=2;
            if(!gpu)p.preload=false;
        }
    }
    uintptr_t ret=gpu?0:original::readFrame(out,src);
    BENCH(preview::timeline.add("read_end",number,gpu);)
#ifdef PREVIEW_PIXEL_CHECK
    if(trial.verify && !gpu && matchesPicture(out,src->w(),src->h())){
        const int at=frameNumber(out);
        auto& p=shownPicture(out);
        if(at>=0 && at<240 && at%20==0){
            std::ofstream frame(hostFile().parent_path()/("check-"+std::to_string(at)+".rgba"),std::ios::binary);
            for(UINT y=0;y<p.h();y++)frame.write(static_cast<char*>(p.data())+size_t(p.stride())*y,p.w()*4);
        }
    }
#endif
    BENCH(
        const double cost=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        const auto cycles=preview::threadCycles()-c0;
    )
    std::lock_guard lock(gate);
    auto& stats=play->stats;
    BENCH(
        if(!stats.requests)stats.start=start;
        stats.readCycles+=cycles;
        stats.ms+=cost;
        if(!gpu)stats.bytes+=uint64_t(src->w())*src->h()*4;
    )
    if(!stats.requests)play->preload=!gpu && direct && seen.layout.zoom==0 && matchesPicture(out,src->w(),src->h());
    stats.requests++;
    if(gpu)++stats.sent;
    return ret;
}
void countShown(){
    auto& stats=play->stats;
    const auto now=Clock::now();
    if(!stats.displayed++)stats.first=now;
    BENCH(else{
        const double gap=std::chrono::duration<double,std::milli>(now-stats.last).count();
        stats.longest=std::max(stats.longest,gap);
        stats.drift+=std::abs(gap-trial.frameMs);
    })
    stats.last=now;
}
void missed(){
    ++play->stats.missed;
    if(persistent(play->drawFailures))play->failure=3;
}
// Shows the picture that the GPU had not finished when it was due.
void showLate(){
    if(!play->screen.present())return missed();
    play->drawFailures=0;
    ++play->stats.presented;
    if(watching)countShown();
}
// True while there is such a picture and the GPU still works on it.
bool unfinished(){
    std::lock_guard lock(gate);
    const auto& screen=play->screen;
    if(screen.waits && screen.finished.passed())showLate();
    return screen.waits;
}
uintptr_t displayFrame(Panel* target,Shown* image) {
    auto site=_ReturnAddress();
    if(site!=shownByPlayer() && site!=shownByScene())return original::displayFrame(target,image);
    bool queued=false,shown=false;
    MappedPicture fallback;
    BENCH(
        const int number=preview::timeline.on?frameNumber(image):-1;
        preview::timeline.add("show_begin",number);
    )
    {
        std::lock_guard lock(gate);
        auto& [queue,hostTarget,color,screen,stats,kind,layoutKnown,preload,failure,sendFailures,drawFailures BENCH(,gpuClock)]=*play;
        seen={target,kind,layout(target)};
        const bool ready=seen.valid=seen.layout.valid();
        layoutKnown=true;
        if(auto f=queue.find(image)){
            queued=true;
            if(ready){
                auto r=preview::fit(seen.layout.box,queue.width,queue.height);
                auto area=preview::viewport(r,queue.width,queue.height,f->w,f->h);
                if(screen.waits)showLate();
                shown=screen.draw(queue,*f,seen.layout.window,r,area);
                // Without our timer the host would look again only much later.
                if(shown && (screen.finished.passed() || !player::looksOften()))shown=screen.present();
                BENCH(if(shown && (area.w!=r.w || area.h!=r.h))++stats.centered;)
            }
            if(!ready && fallback.open(queue,image,*f)){
                ++stats.mapped;
                BENCH(stats.bytes+=uint64_t(f->w)*f->h*4;)
            }
            else if(!shown){
                *f={};
                // A minimized or fixed-zoom panel can't take small frames. Drop them and keep
                // the GPU path for when the panel is valid again, unless drawing itself keeps failing.
                if(ready BENCH(|| !trial.recover))missed();
                BENCH(else ++stats.dropped;)
            }
            else {
                if(!screen.waits){drawFailures=0;++stats.presented;}
            }
        }
        // The host has read this one back, mostly because the queue was full. Show it in the same window: without the window the
        // picture that the host has shown last comes to light until it draws this one.
        else if(ready && direct && !failure && screen.child && matchesPicture(image,queue.width,queue.height)){
            const auto& p=shownPicture(image);
            if(screen.waits)showLate();
            shown=screen.draw(queue,p.data(),p.stride(),p.w(),p.h(),seen.layout.window,preview::fit(seen.layout.box,p.w(),p.h())) && screen.present();
            if(shown)++stats.presented;
        }
        if(!ready || failure)queue.dropFree();
        // After a single missed frame keep the previous picture instead of uncovering the host's old one.
        if(!shown && screen.child && !(queued && ready && !failure))screen.hide();
    }
    uintptr_t ret=0;
    if(fallback.staging || !(queued || shown))ret=original::displayFrame(target,image);
    BENCH(preview::timeline.add("show_end",number,shown);)
    if(watching && (!queued || shown || fallback.staging)){
        std::lock_guard lock(gate);
        if(!play->screen.waits || !shown)countShown();
    }
    return ret;
}
Setting settings[]{
    {IDC_DIRECT,L"Direct3D",{{"direct",&direct}},[]{return added;}},
    {IDC_PACE,L"Pace",{{"pace",&pace}},[]{return added;},IDC_DIRECT},
    {IDC_EXPORT,L"Export",{{"export",&exports}},[]{return added;},IDC_DIRECT,false}, // the video would not look quite the same
};
// A playback starts, on the UI thread and before the host orders a picture for it. If nobody has told of the end of the one
// before, that one ends here.
void begin(){
    std::lock_guard lock(gate);
    if(play->stats.requests)play.emplace();
}
void turn(bool playing,bool){
    static bool before=false; // the calls never overlap
    const bool again=std::exchange(before,playing) && playing;
    std::lock_guard lock(gate);
    if(playing){
        // An end and a start told at once. Without the hooks of the player begin() has not been called. The first pictures are
        // in the queue already and stay, but what the old playback has counted is not for this one.
        if(again && !player::added){
            play->stats={};
            play->layoutKnown=false;
            play->failure=play->sendFailures=play->drawFailures=0;
        }
        return;
    }
    ended={};
    // The next one may have begun by now. Then begin() has ended the old one, and the pictures of this one must stay.
    if(player::added && editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_PLAY)return;
    ended={play->stats BENCH(,seen.layout.box,seen.layout.zoom,play->layoutKnown && seen.valid,play->failure,play->queue.peakBytes)};
    play.emplace();
}
const Feature feature{.add=add,.settings=settings,.turn=turn};
}
namespace player {
// The host looks at its pictures on the UI thread, about 64 times a second. Each time it orders at most four pictures
// and four pieces of sound, and shows or drops at most four pictures. For one that is due soon it polls the clock for up
// to 16 ms while it holds the playback lock, which also keeps the render thread from queuing finished pictures.
// Have it look exactly when the next picture is due instead, or soon again when it has to catch up, and shrink the
// polling to 1 ms. In between the UI thread is free.
HANDLE lookTimer{}; // makes the host look
constexpr int lookPeriod=15; // ms. The host asks for 12, and gets 15.6 from its own timer.
preview::StartGate startGate;
std::atomic<bool> yieldWait{true};
bool looksOften(){return added && yieldWait;}
// Null before Windows 10 1803.
HANDLE fineTimer(){return CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);}
// A playback starts its timer. The host makes one and keeps it to the end; put ours in its place.
void setTimer(HANDLE* timer,int period){
    if(_ReturnAddress()==startsTimer()){
        if(*timer!=lookTimer)CloseHandle(std::exchange(*timer,lookTimer));
        period=lookPeriod;
        startGate={};
        display::begin();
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
    display::unfinished();
    BENCH(if(preview::timeline.on)preview::timeline.add("update_begin",int(player->queued()),playClock(player));)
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
    BENCH(if(preview::timeline.on)preview::timeline.add("update_end",int(player->queued()));)
    if(!playing())return;
    LARGE_INTEGER due;
    due.QuadPart=-int64_t(preview::nextLook(untilNext(player),lookPeriod/1000.,display::unfinished())*1e7);
    SetWaitableTimer(lookTimer,&due,lookPeriod,nullptr,nullptr,FALSE);
}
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
bool install(avihook::Group& group,const nsb::Image& disk){
    struct Timer { HANDLE handle; ~Timer(){if(handle)CloseHandle(handle);} } timer{hasAll(disk)?fineTimer():nullptr};
    if(!timer.handle || !add(group,disk))return false;
    lookTimer=std::exchange(timer.handle,nullptr); // the host closes it once a playback has taken it
    return true;
}
Setting settings[]{{IDC_YIELD,L"YieldWait",{{"wait",&yieldWait}},[]{return added;}}};
const Feature feature{.add=install,.settings=settings,.changed=[]{pollWindow.set(yieldWait);}};
}
