#pragma once
#include "shapes.h"
#include "texts.h"
#include "control_codes.h"
#include "media.h"
#include "model_files.h"
#include "copies.h"
#include "script_shaders.h"
#include "texture_store.h"
#include "vertices.h"
#include "show_time.h"
#include "playback.h"
namespace {
std::atomic<bool> keepViews{true};
using scriptsJit=preview::Scripts<0>;
using scriptsLua=preview::Scripts<1>;
// Benchmark only: key=value lines in PreviewBench.flag, applied when a playback starts.
void loadBench(){
    std::ifstream f(csv.parent_path()/L"PreviewBench.flag");
    std::string line;
    bench.commands=bench.counts=bench.trace=false;
    while(std::getline(f,line)){
        auto eq=line.find('=');
        if(eq==std::string::npos)continue;
        auto key=line.substr(0,eq);
        bool on=line.compare(eq+1,1,"1")==0;
        if(key=="direct")direct=on;
        else if(key=="seed")bench.seed=on;
        else if(key=="recover")bench.recover=on;
        else if(key=="clock")bench.clock=on;
        else if(key=="commands")bench.commands=on;
        else if(key=="counts")bench.counts=on;
        else if(key=="trace")bench.trace=on;
        else if(key=="wait")setWait(on);
        else if(key=="figures")gpuFigures=on;
        else if(key=="texts")gpuTexts=on;
        else if(key=="patterns")sharedPatterns=on;
        else if(key=="tags")ownTags=on;
        else if(key=="outlines")directOutlines=on;
        else if(key=="ahead")readAhead=on;
        else if(key=="blocks")reuseBlocks=on;
        else if(key=="stills")countOnce=on;
        else if(key=="models")keepModels=on;
        else if(key=="parts")copyParts=on;
        else if(key=="shares")shareStills=on;
        else if(key=="views")keepViews=on;
        else if(key=="pace")pace=on;
        else if(key=="vertices")freshVertices=on;
        else if(key=="room")keepRoom=on;
        else if(key=="lend")lendCopies=on;
        else if(key=="reads")tradeReads=on;
        else if(key=="strokes")gpuStrokes=on;
        else if(key=="sources")tradeSources=on;
        else if(key=="scripts")scriptsJit::on=scriptsLua::on=on;
#ifdef PREVIEW_PIXEL_CHECK
        else if(key=="verify")bench.verify=on;
#endif
    }
}
bool viewsReady=false,scriptsReady=false;
void onState(void*) {
    bool playing=editor->get_edit_state()==EDIT_HANDLE::EDIT_STATE_PLAY;
    EDIT_INFO info{};
    if(playing && !csv.empty())editor->get_edit_info(&info,sizeof info);
    std::scoped_lock lock(gate,figureGate);
    if(playing)frameMs=info.rate>0?1000.*info.scale/info.rate:0;
    if(playing && !csv.empty())loadBench();
    if(playing && bench.trace)preview::timeline.start();
    if(playing && (bench.commands || bench.counts))preview::commands.start(hostContext(),bench.counts,tscHz);
    watching=playing;
    preview::views.on=playing && keepViews && viewsReady;
    roomy=keepRoom && createOriginal && editor->get_edit_state()!=EDIT_HANDLE::EDIT_STATE_EDIT;
    if(!roomy)usualRoom();
    if(!playing && stats.requests) {
        previous=stats;
        if(!csv.empty()) {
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
            auto path=csv.parent_path()/"visibility064.csv";
            bool first=!fs::exists(path,e) || fs::file_size(path,e)==0;
            std::ofstream v(path,std::ios::app);
            if(first)v<<"culled,clipped,camera_culled,camera_clipped,skipped_pixels\n";
            v<<stats.culled<<','<<stats.clipped<<','<<stats.cameraCulled<<','
             <<stats.cameraClipped<<','<<stats.skippedPixels<<'\n';
        }
    }
    preview::commands.asker=&cloning;
    if(!playing){
        preview::timeline.save(csv.parent_path()/"trace.csv");
        preview::commands.save(csv.parent_path()/"commands.csv");
        preview::views.clear();
        painter={};textPainter={};
        {std::lock_guard hold(movies.lock);movies.shown.clear();}
        {std::lock_guard hold(lastRead.lock);lastRead.picture.reset();}
        {std::lock_guard hold(blocks.lock);blocks.clear();}
        models.clear(false);
        gpuClock.reset();
        screen.close();color.reset();queue.finish();ready=failed=layoutKnown=preload=false;failure=sendFailures=drawFailures=0;stats={};
    }
}
}
