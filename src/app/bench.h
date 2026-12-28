#pragma once
#include "options.h"
#include "bench.hooks.h"
#include <intrin.h>
#include <fstream>
namespace measure {
fs::path csv; // empty without PreviewBench.flag
// Only for benchmarks: without a file PreviewBench.flag next to the host when it starts, none of this runs.
double tscHz=0;
struct Options { bool commands=false,counts=false,trace=false; } options;
struct Tasks { uint64_t number=0,cycles=0; double ms=0; DWORD thread=0; };
std::mutex taskLock;
Tasks tasks; // of this playback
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
    const auto start=display::Clock::now();
    const auto c0=preview::threadCycles();
    original::renderTask(task);
    const auto cycles=preview::threadCycles()-c0;
    std::lock_guard lock(taskLock);
    ++tasks.number;
    tasks.thread=GetCurrentThreadId();
    tasks.cycles+=cycles;
    tasks.ms+=std::chrono::duration<double,std::milli>(display::Clock::now()-start).count();
}
// key=value lines in PreviewBench.flag, applied when a playback starts.
void loadBench(){
    using preview::trial;
    const std::pair<const char*,bool*> own[]{{"commands",&options.commands},{"counts",&options.counts},{"trace",&options.trace}};
    const Switch shared[]{{"seed",&trial.seed},{"recover",&trial.recover},{"clock",&trial.clock},
#ifdef PREVIEW_PIXEL_CHECK
        {"verify",&trial.verify},
#endif
    };
    std::ifstream f(csv.parent_path()/L"PreviewBench.flag");
    std::string line;
    options={};
    while(std::getline(f,line)){
        const auto eq=line.find('=');
        if(eq==std::string::npos)continue;
        const auto key=line.substr(0,eq);
        const bool on=line.compare(eq+1,1,"1")==0;
        for(auto& [name,value]:own)if(key==name)*value=on;
        for(const auto& w:shared)if(key==w.key)*w.on=on;
        for(const auto part:features())for(const auto& s:part->settings)for(const auto& w:s.switches)if(w.on && key==w.key)*w.on=on;
    }
    for(const auto part:features())if(part->changed)part->changed();
}
void writeRow(const Result& r){
    const auto& [stats,box,zoom,ready,failure,peakBytes]=r.shown;
    const auto& drawn=r.drawn;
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
     <<','<<box.x<<','<<box.y<<','<<box.w<<','<<box.h<<','<<zoom<<','<<ready
     <<','<<stats.storedW<<','<<stats.storedH<<','<<stats.mapped<<','<<peakBytes<<','<<stats.startupMs()
     <<','<<stats.resizes<<','<<stats.centered<<','<<stats.format<<','<<preview::trial.seed
     <<','<<preview::trial.recover<<','<<stats.seeded<<','<<stats.dropped<<','<<stats.gpuMs<<','<<stats.gpuFrames
     <<','<<tasks.number<<','<<tasks.ms<<','<<(tscHz?tasks.cycles*1000/tscHz:0)
     <<','<<(tscHz?stats.readCycles*1000/tscHz:0)<<','<<tasks.thread
     <<','<<*setting(IDC_FIGURES)->switches[0].on<<','<<drawn.draws<<','<<drawn.shaderDraws
     <<','<<(stats.displayed>1?stats.drift/(stats.displayed-1):0)<<','<<stats.longest
     <<','<<*setting(IDC_TEXTS)->switches[0].on<<','<<drawn.texts<<','<<drawn.mixedTexts<<'\n';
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
void start(double frameMs){
    loadBench();
    preview::trial.frameMs=frameMs;
    {std::lock_guard lock(taskLock);tasks={};}
    if(options.trace)preview::timeline.start();
    if(added && (options.commands || options.counts))preview::commands.start(hostContext(),options.counts,tscHz);
}
void save(const Result* shown){ // null: no picture was asked for
    {
        std::lock_guard lock(taskLock);
        if(shown)writeRow(*shown);
        tasks={};
    }
    preview::timeline.save(csv.parent_path()/"trace.csv");
    preview::commands.save(csv.parent_path()/"commands.csv");
}
const Feature feature{.add=install};
}
