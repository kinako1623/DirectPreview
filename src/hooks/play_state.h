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
#include "sound.h"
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
        else if(key=="wait")player::setWait(on);
        else if(key=="figures")gpuFigures=on;
        else if(key=="texts")gpuTexts=on;
        else if(key=="patterns")patterns::sharedPatterns=on;
        else if(key=="tags")tags::ownTags=on;
        else if(key=="outlines")texts::directOutlines=on;
        else if(key=="ahead")movies::readAhead=on;
        else if(key=="blocks")blocks::reuseBlocks=on;
        else if(key=="stills")stills::countOnce=on;
        else if(key=="models")models::keepModels=on;
        else if(key=="parts")drawing::copyParts=on;
        else if(key=="shares")buffers::shareStills=on;
        else if(key=="views")keepViews=on;
        else if(key=="pace")display::pace=on;
        else if(key=="vertices")vertices::freshVertices=on;
        else if(key=="room")buffers::keepRoom=on;
        else if(key=="lend")lending::lendCopies=on;
        else if(key=="reads")reads::tradeReads=on;
        else if(key=="strokes")gpuStrokes=on;
        else if(key=="sources")shaders::tradeSources=on;
        else if(key=="scripts")scriptsJit::on=scriptsLua::on=on;
#ifdef PREVIEW_PIXEL_CHECK
        else if(key=="verify")bench.verify=on;
#endif
    }
}
bool scriptsReady=false;
void onState(void*) {
    const auto state=editor->get_edit_state();
    const bool playing=state==EDIT_HANDLE::EDIT_STATE_PLAY;
    EDIT_INFO info{};
    if(playing && !csv.empty())editor->get_edit_info(&info,sizeof info);
    std::scoped_lock lock(gate,figureGate);
    if(playing)frameMs=info.rate>0?1000.*info.scale/info.rate:0;
    if(playing && !csv.empty())loadBench();
    if(playing && bench.trace)preview::timeline.start();
    if(playing && (bench.commands || bench.counts))preview::commands.start(hostContext(),bench.counts,tscHz);
    watching=playing;
    preview::views.on=playing && keepViews && buffers::added;
    buffers::roomy=buffers::keepRoom && buffers::added && state!=EDIT_HANDLE::EDIT_STATE_EDIT;
    if(!buffers::roomy)buffers::usualRoom();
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
        }
    }
    preview::commands.asker=&buffers::cloning;
    if(!playing){
        preview::timeline.save(csv.parent_path()/"trace.csv");
        preview::commands.save(csv.parent_path()/"commands.csv");
        preview::views.clear();
        painter={};textPainter={};
        {std::lock_guard hold(movies::asked.lock);movies::asked.shown.clear();}
        {std::lock_guard hold(blocks::spares.lock);blocks::spares.clear();}
        models::files.clear(false);
        display::gpuClock.reset();
        screen.close();display::color.reset();queue.finish();ready=failed=layoutKnown=preload=false;failure=sendFailures=drawFailures=0;stats={};
    }
}
}
