#pragma once
// Finds out where the time of a playback goes. Only "build.cmd bench" defines PREVIEW_BENCH. The plugin that is given out has
// nothing of what stands in BENCH().
#ifndef PREVIEW_BENCH
#define BENCH(...)
#else
#define BENCH(...) __VA_ARGS__
#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <intrin.h>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace preview {
// When each step of a frame happens. The GPU's end of a frame comes from a thread that only waits for it.
class Timeline {
public:
    std::atomic<bool> on{false};
    void add(const char* what,int frame=-1,double value=0){
        if(!on)return;
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        const auto i=count++;
        if(i<events.size())events[i]={t.QuadPart,what,frame,value};
    }
    void start(){
        if(on)return;
        events.assign(1<<18,{});
        count=0;
        closing=false;
        worker=std::thread([this]{follow();});
        on=true;
    }
    // Reports gpu_done once the GPU has passed this value.
    void follow(ID3D11Fence* fence,UINT64 value,int frame){
        if(!on || !fence)return;
        {std::lock_guard hold(lock);waiting.push_back({fence,value,frame});}
        wake.notify_one();
    }
    void save(const std::filesystem::path& path){
        if(!on)return;
        on=false;
        {std::lock_guard hold(lock);closing=true;}
        wake.notify_one();
        worker.join();
        {std::lock_guard hold(lock);waiting.clear();}
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        std::ofstream out(path);
        out<<"ms,event,frame,value\n";
        const auto n=std::min(count.load(),events.size());
        for(size_t i=0;i<n;i++)if(events[i].what)
            out<<double(events[i].time-events[0].time)*1000/double(f.QuadPart)<<','<<events[i].what<<','<<events[i].frame<<','<<events[i].value<<'\n'; // kept: a late event may still arrive
    }
private:
    struct Event { int64_t time; const char* what; int frame; double value; };
    struct Point { Microsoft::WRL::ComPtr<ID3D11Fence> fence; UINT64 value; int frame; };
    std::vector<Event> events;
    std::atomic<size_t> count{};
    std::mutex lock;
    std::condition_variable wake;
    std::deque<Point> waiting;
    std::thread worker;
    bool closing=false;
    void follow(){
        const HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        for(;;){
            Point p;
            {
                std::unique_lock hold(lock);
                wake.wait(hold,[&]{return closing || !waiting.empty();});
                if(closing)break;
                p=std::move(waiting.front());
                waiting.pop_front();
            }
            if(p.fence->GetCompletedValue()<p.value && SUCCEEDED(p.fence->SetEventOnCompletion(p.value,event)))WaitForSingleObject(event,1000);
            add("gpu_done",p.frame);
        }
        CloseHandle(event);
    }
};
inline Timeline timeline;
inline thread_local const void* asker{}; // for whom the host's general copy function works
// Switches from PreviewBench.flag, for A/B runs in one build.
inline struct Trial {
    std::atomic<bool> seed{true},recover{true},verify{false},clock{false};
    std::atomic<double> frameMs{0}; // of the project
} trial;
inline uint64_t threadCycles(){
    ULONG64 c{};
    QueryThreadCycleTime(GetCurrentThread(),&c);
    return c;
}

// GPU time, or pipeline statistics, and CPU time of every draw, dispatch, copy and clear on the host's context,
// summed over the commands that look alike. D3D11 rewrites the method table of a context while it runs, so patched
// entries get lost. The context gets a table of ours instead, whose entries jump through the live one.
class Commands {
public:
    void start(ID3D11DeviceContext* host,bool statistics,double tscHz){
        if(context || !host)return;
        std::lock_guard hold(lock);
        context=host;
        counts=statistics;
        tsc=tscHz;
        context->GetDevice(&device);
        live=*reinterpret_cast<Method**>(host);
        static BYTE* const code=static_cast<BYTE*>(VirtualAlloc(nullptr,methods*16,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE));
        if(!code){context=nullptr;device.Reset();return;}
        for(int i=0;i<methods;i++){ // mov rax,[live+i]; jmp rax
            const auto p=code+i*16;
            const auto from=live+i;
            p[0]=0x48;p[1]=0xA1;memcpy(p+2,&from,sizeof from);p[10]=0xFF;p[11]=0xE0;
            table[i]=reinterpret_cast<Method>(p);
        }
        [&]<int... k>(std::integer_sequence<int,k...>){((table[watched[k].method]=&call<k>),...);}(std::make_integer_sequence<int,int(std::size(watched))>{});
        *reinterpret_cast<Method**>(host)=table;
    }
    void frame(){if(context){std::lock_guard hold(lock);++frames;}}
    // Commands the GPU has not finished yet are left out; the sums are scaled to the ones that are.
    void save(const std::filesystem::path& path){
        if(!context)return;
        std::lock_guard hold(lock);
        *reinterpret_cast<Method**>(context)=live;
        std::ofstream out(path);
        out<<"calls,gpu_ms,cpu_ms,pixels,threads,vertices,command\n";
        const double n=issued?double(frames)*double(resolved)/double(issued):0;
        if(n>0)for(auto& [name,s]:sums)
            out<<s.calls/n<<','<<s.gpu/n<<','<<(tsc>0?s.cpu*1000/tsc/n:0)<<','<<s.pixels/n<<','<<s.threads/n<<','<<s.vertices/n<<",\""<<name<<"\"\n";
        context=nullptr;
        device.Reset();
        waiting.clear();spare.clear();sums.clear();
        issued=resolved=frames=0;frequency=0;
    }
private:
    using Method=uintptr_t(*)(void*,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t);
    struct Watched { const char* name; int method; };
    static constexpr Watched watched[]={{"DrawIndexed",12},{"Draw",13},{"DrawIndexedInstanced",20},{"DrawInstanced",21},{"DrawAuto",38},
        {"DrawInstancedIndirect",40},{"Dispatch",41},{"CopySubresourceRegion",46},{"CopyResource",47},{"UpdateSubresource",48},
        {"ClearRenderTargetView",50},{"ClearUnorderedAccessViewFloat",52},{"GenerateMips",54},{"ResolveSubresource",57}};
    static constexpr int methods=256;
    static constexpr size_t mostWaiting=4000;
    template<class T>using Com=Microsoft::WRL::ComPtr<T>;
    struct Sum { double calls=0,gpu=0,cpu=0,pixels=0,threads=0,vertices=0; };
    struct Pending { std::string name; Com<ID3D11Query> first,last; uint64_t cycles; };
    std::mutex lock;
    ID3D11DeviceContext* context{};
    Com<ID3D11Device> device;
    Method* live{};
    Method table[methods]{};
    bool counts=false;
    double frequency=0,tsc=0;
    uint64_t issued=0,resolved=0,frames=0;
    std::map<std::string,Sum> sums;
    std::deque<Pending> waiting;
    std::vector<Com<ID3D11Query>> spare;

    static std::string size(ID3D11Resource* r){
        Com<ID3D11Texture2D> t;
        if(!r)return "-";
        if(FAILED(r->QueryInterface(IID_PPV_ARGS(&t))))return "buffer";
        D3D11_TEXTURE2D_DESC d;
        t->GetDesc(&d);
        char s[64];
        sprintf_s(s,"%ux%u format %d%s",d.Width,d.Height,int(d.Format),d.MipLevels>1?" mips":"");
        return s;
    }
    static std::string size(ID3D11View* v){
        Com<ID3D11Resource> r;
        if(v)v->GetResource(&r);
        return size(r.Get());
    }
    std::string describe(const Watched& w,uintptr_t a,uintptr_t b,uintptr_t c,uintptr_t f){
        const std::string name=w.name;
        char s[64];
        switch(w.method){
        case 41: {
            Com<ID3D11ComputeShader> shader;Com<ID3D11UnorderedAccessView> to;Com<ID3D11ShaderResourceView> from;
            context->CSGetShader(&shader,nullptr,nullptr);
            context->CSGetUnorderedAccessViews(0,1,&to);
            context->CSGetShaderResources(0,1,&from);
            sprintf_s(s," %ux%ux%u shader %p ",UINT(a),UINT(b),UINT(c),static_cast<void*>(shader.Get()));
            return name+s+size(to.Get())+" <- "+size(from.Get());
        }
        case 46: return name+' '+size(reinterpret_cast<ID3D11Resource*>(a))+" <- "+size(reinterpret_cast<ID3D11Resource*>(f));
        case 47: return name+' '+size(reinterpret_cast<ID3D11Resource*>(a))+" <- "+size(reinterpret_cast<ID3D11Resource*>(b));
        case 48: return name+' '+size(reinterpret_cast<ID3D11Resource*>(a));
        case 50: case 52: case 54: return name+' '+size(reinterpret_cast<ID3D11View*>(a));
        case 57: return name;
        }
        Com<ID3D11PixelShader> shader;Com<ID3D11RenderTargetView> to;Com<ID3D11ShaderResourceView> from;
        context->PSGetShader(&shader,nullptr,nullptr);
        context->OMGetRenderTargets(1,&to,nullptr);
        context->PSGetShaderResources(0,1,&from);
        sprintf_s(s," shader %p ",static_cast<void*>(shader.Get()));
        return name+s+size(to.Get())+" <- "+size(from.Get());
    }
    Com<ID3D11Query> query(){
        Com<ID3D11Query> q;
        if(!spare.empty()){q=std::move(spare.back());spare.pop_back();return q;}
        D3D11_QUERY_DESC d{counts?D3D11_QUERY_PIPELINE_STATISTICS:D3D11_QUERY_TIMESTAMP,0};
        device->CreateQuery(&d,&q);
        return q;
    }
    void measureFrequency(){
        Com<ID3D11Query> q;
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT t{};
        frequency=-1;
        if(FAILED(device->CreateQuery(&d,&q)))return;
        context->Begin(q.Get());context->End(q.Get());
        while(context->GetData(q.Get(),&t,sizeof t,0)==S_FALSE)Sleep(0);
        if(t.Frequency)frequency=double(t.Frequency);
    }
    // Takes in what the GPU has finished. Waits for it only when too many are open.
    void collect(){
        while(!waiting.empty()){
            auto& p=waiting.front();
            const UINT flags=waiting.size()>mostWaiting?0:D3D11_ASYNC_GETDATA_DONOTFLUSH;
            D3D11_QUERY_DATA_PIPELINE_STATISTICS d{};
            UINT64 a{},b{};
            const auto got=[&](ID3D11Query* q,void* to,UINT bytes){
                HRESULT h;
                while((h=context->GetData(q,to,bytes,flags))==S_FALSE && !flags)Sleep(0);
                return h;
            };
            auto h=counts?got(p.first.Get(),&d,sizeof d):got(p.last.Get(),&b,sizeof b);
            if(h==S_FALSE)return;
            if(!counts && h==S_OK)h=got(p.first.Get(),&a,sizeof a);
            if(h==S_OK){
                auto& s=sums[p.name];
                ++s.calls;s.cpu+=double(p.cycles);
                if(counts){s.pixels+=double(d.PSInvocations);s.threads+=double(d.CSInvocations);s.vertices+=double(d.VSInvocations);}
                else if(b>a && frequency>0)s.gpu+=double(b-a)*1000/frequency;
                ++resolved;
            }
            spare.push_back(std::move(p.first));
            if(p.last)spare.push_back(std::move(p.last));
            waiting.pop_front();
        }
    }
    template<int i>static uintptr_t call(void* o,uintptr_t a,uintptr_t b,uintptr_t c,uintptr_t d,uintptr_t e,uintptr_t f,uintptr_t g,uintptr_t h);
};
inline Commands commands;
template<int i>uintptr_t Commands::call(void* o,uintptr_t a,uintptr_t b,uintptr_t c,uintptr_t d,uintptr_t e,uintptr_t f,uintptr_t g,uintptr_t h){
    auto& me=commands;
    thread_local bool inside=false;
    const auto real=[&]{return me.live[watched[i].method](o,a,b,c,d,e,f,g,h);};
    if(inside)return real();
    std::lock_guard hold(me.lock);
    if(!me.context)return real();
    struct Inside { bool& flag; Inside(bool& f):flag(f){flag=true;} ~Inside(){flag=false;} } nested(inside);
    if(!me.frequency)me.measureFrequency();
    static const auto host=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    static const auto size=reinterpret_cast<const IMAGE_NT_HEADERS*>(host+reinterpret_cast<const IMAGE_DOS_HEADER*>(host)->e_lfanew)->OptionalHeader.SizeOfImage;
    const auto site=reinterpret_cast<uintptr_t>(asker?asker:_ReturnAddress())-host;
    char at[24]{};
    if(site<size)sprintf_s(at," at %zx",site); // which part of the host asked for it
    Pending p{me.describe(watched[i],a,b,c,f)+at,me.query(),me.counts?nullptr:me.query(),0};
    if(!p.first || (!me.counts && !p.last))return real();
    if(me.counts)me.context->Begin(p.first.Get());else me.context->End(p.first.Get());
    const auto start=__rdtsc();
    const auto result=real();
    p.cycles=__rdtsc()-start;
    me.context->End(me.counts?p.first.Get():p.last.Get());
    me.waiting.push_back(std::move(p));
    ++me.issued;
    me.collect();
    return result;
}
}
#endif
