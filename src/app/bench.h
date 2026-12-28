#pragma once
// Only "build.cmd bench" includes this.
#include "options.h"
#include <intrin.h>
namespace measure {
fs::path csv; // empty without PreviewBench.flag
double tscHz=0;
struct Options { bool commands=false,counts=false,trace=false; } options;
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
        "read_cpu_ms,figures,draws,shader_draws,"
        "drift_ms,longest_ms,texts,text_draws,mixed_texts\n";
    f<<direct.load()<<','<<stats.requests<<','<<stats.scaled<<','<<stats.displayed<<','<<stats.fps()
     <<','<<stats.bytes<<','<<stats.ms<<','<<stats.sent<<','<<stats.presented<<','<<stats.missed<<','<<failure
     <<','<<box.x<<','<<box.y<<','<<box.w<<','<<box.h<<','<<zoom<<','<<ready
     <<','<<stats.storedW<<','<<stats.storedH<<','<<stats.mapped<<','<<peakBytes<<','<<stats.startupMs()
     <<','<<stats.resizes<<','<<stats.centered<<','<<stats.format<<','<<preview::trial.seed
     <<','<<preview::trial.recover<<','<<stats.seeded<<','<<stats.dropped<<','<<stats.gpuMs<<','<<stats.gpuFrames
     <<','<<(tscHz?stats.readCycles*1000/tscHz:0)
     <<','<<*setting(IDC_FIGURES)->switches[0].on<<','<<drawn.draws<<','<<drawn.shaderDraws
     <<','<<(stats.displayed>1?stats.drift/(stats.displayed-1):0)<<','<<stats.longest
     <<','<<*setting(IDC_TEXTS)->switches[0].on<<','<<drawn.texts<<','<<drawn.mixedTexts<<'\n';
}
void prepare(){
    const auto folder=hostFile().parent_path();
    if(!fs::is_regular_file(folder/L"PreviewBench.flag"))return;
    csv=folder/L"bench.csv";
    // Thread cycle counts tick at the TSC rate; calibrate it once against the performance counter.
    LARGE_INTEGER f{},a{},b{};
    QueryPerformanceFrequency(&f);QueryPerformanceCounter(&a);
    auto r0=__rdtsc();
    Sleep(50);
    auto r1=__rdtsc();
    QueryPerformanceCounter(&b);
    tscHz=double(r1-r0)*f.QuadPart/double(b.QuadPart-a.QuadPart);
}
void start(double frameMs){
    loadBench();
    preview::trial.frameMs=frameMs;
    if(options.trace)preview::timeline.start();
    if(usable(*setting(IDC_DIRECT)) && (options.commands || options.counts))preview::commands.start(hostContext(),options.counts,tscHz);
}
void save(const Result* shown){ // null: no picture was asked for
    if(shown)writeRow(*shown);
    preview::timeline.save(csv.parent_path()/"trace.csv");
    preview::commands.save(csv.parent_path()/"commands.csv");
}
}
