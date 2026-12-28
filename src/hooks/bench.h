#pragma once
#include "state.h"
#include "bench.hooks.h"
namespace measure {
// Only for benchmarks: without a file PreviewBench.flag next to the host when it starts, none of this runs.
double tscHz=0;
uint64_t threadCycles(){
    ULONG64 c{};
    QueryThreadCycleTime(GetCurrentThread(),&c);
    return c;
}
// Cycles the render thread spent computing versus the task's wall time.
// The gap is waiting, mostly for the GPU or for room in the playback buffer.
struct VideoTask {
    void* table;
    Worker* worker;
    int kind,scene,number;
    unsigned char reserved[60];
    void** callback; // only the standard player's task has this one
};
static_assert(offsetof(VideoTask,callback)==0x58);
void renderTask(VideoTask* task){
    if(!watching || !direct || task->kind!=3 || task->number<0 ||
       task->table!=videoTasks() || !task->callback || *task->callback!=playerTask() ||
       task->number<task->worker->first())
        return original::renderTask(task);
    const auto start=Clock::now();
    const auto c0=threadCycles();
    original::renderTask(task);
    const auto cycles=threadCycles()-c0;
    std::lock_guard lock(gate);
    ++stats.tasks;
    stats.renderThread=GetCurrentThreadId();
    stats.taskCycles+=cycles;
    stats.taskMs+=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
// key=value lines in PreviewBench.flag, applied when a playback starts.
void loadBench(){
    const std::pair<const char*,bool*> own[]{{"seed",&bench.seed},{"recover",&bench.recover},{"clock",&bench.clock},
        {"commands",&bench.commands},{"counts",&bench.counts},{"trace",&bench.trace},
#ifdef PREVIEW_PIXEL_CHECK
        {"verify",&bench.verify},
#endif
    };
    std::ifstream f(csv.parent_path()/L"PreviewBench.flag");
    std::string line;
    bench.commands=bench.counts=bench.trace=false;
    while(std::getline(f,line)){
        const auto eq=line.find('=');
        if(eq==std::string::npos)continue;
        const auto key=line.substr(0,eq);
        const bool on=line.compare(eq+1,1,"1")==0;
        for(auto& [name,value]:own)if(key==name)*value=on;
        for(const auto part:features())for(const auto& s:part->settings)for(const auto& w:s.switches)if(w.on && key==w.key)*w.on=on;
    }
    for(const auto part:features())if(part->changed)part->changed();
}
void writeRow(){
    std::error_code e;
    bool fresh=!fs::exists(csv,e) || fs::file_size(csv,e)==0;
    std::ofstream f(csv,std::ios::app);
    if(fresh)f<<"direct,requests,scaled,displayed,fps,bytes,ms,sent,presented,missed,failure,box_x,box_y,box_w,box_h,"
        "zoom,ready,stored_w,stored_h,mapped,peak_shared,startup_ms,resizes,centered,"
        "format,seed,recover,seeded,dropped,gpu_ms,gpu_frames,"
        "tasks,task_ms,task_cpu_ms,read_cpu_ms,render_tid,figures,draws,shader_draws,"
        "drift_ms,longest_ms,texts,text_draws,mixed_texts\n";
    f<<direct.load()<<','<<stats.requests<<','<<stats.scaled<<','<<stats.displayed<<','<<stats.fps()
     <<','<<stats.bytes<<','<<stats.ms<<','<<stats.sent<<','<<stats.presented<<','<<stats.missed<<','<<failure
     <<','<<last.box.x<<','<<last.box.y<<','<<last.box.w<<','<<last.box.h<<','<<last.zoom<<','<<ready
     <<','<<stats.storedW<<','<<stats.storedH<<','<<stats.mapped<<','<<queue.peakBytes<<','<<stats.startupMs()
     <<','<<stats.resizes<<','<<stats.centered<<','<<stats.format<<','<<bench.seed
     <<','<<bench.recover<<','<<stats.seeded<<','<<stats.dropped<<','<<stats.gpuMs<<','<<stats.gpuFrames
     <<','<<stats.tasks<<','<<stats.taskMs<<','<<(tscHz?stats.taskCycles*1000/tscHz:0)
     <<','<<(tscHz?stats.readCycles*1000/tscHz:0)<<','<<stats.renderThread
     <<','<<gpuFigures.load()<<','<<stats.draws<<','<<stats.shaderDraws
     <<','<<(stats.displayed>1?stats.drift/(stats.displayed-1):0)<<','<<stats.longest
     <<','<<gpuTexts.load()<<','<<stats.texts<<','<<stats.mixedTexts<<'\n';
}
bool install(avihook::Group& group,const nsb::Image& disk){
    const auto folder=hostFile().parent_path();
    if(!fs::is_regular_file(folder/L"PreviewBench.flag"))return false;
    csv=folder/L"bench.csv";
    // Thread cycle counts tick at the TSC rate; calibrate it once against the performance counter.
    LARGE_INTEGER f{},a{},b{};
    QueryPerformanceFrequency(&f);QueryPerformanceCounter(&a);
    auto r0=__rdtsc();
    Sleep(50);
    auto r1=__rdtsc();
    QueryPerformanceCounter(&b);
    tscHz=double(r1-r0)*f.QuadPart/double(b.QuadPart-a.QuadPart);
    return add(group,disk);
}
void turn(bool playing,bool){
    if(csv.empty())return;
    if(playing){
        loadBench();
        if(bench.trace)preview::timeline.start();
        if(bench.commands || bench.counts)preview::commands.start(hostContext(),bench.counts,tscHz);
        return;
    }
    if(stats.requests)writeRow();
    preview::timeline.save(csv.parent_path()/"trace.csv");
    preview::commands.save(csv.parent_path()/"commands.csv");
}
const Feature feature{.add=install,.turn=turn};
}
