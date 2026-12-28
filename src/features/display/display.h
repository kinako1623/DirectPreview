#pragma once
#include "../feature.h"
#include "present.h"
#include <chrono>
// Shows the pictures of a playback with Direct3D 11 when they are due, and hands over its sound in time.
namespace display {
extern const Feature feature;
using Clock=std::chrono::steady_clock;
struct Counts {
    uint64_t requests=0,displayed=0,sent=0,presented=0,missed=0,mapped=0;
    UINT storedW=0,storedH=0;
    Clock::time_point first{},last{};
    BENCH(
        double drift=0,longest=0; // how unevenly the pictures were shown
        uint64_t scaled=0,bytes=0,seeded=0,dropped=0,gpuFrames=0,readCycles=0;
        UINT resizes=0,centered=0,format=0;
        double gpuMs=0,ms=0;
        Clock::time_point start{};
        double startupMs() const {return displayed?std::chrono::duration<double,std::milli>(first-start).count():0;}
    )
    double fps() const {
        auto sec=std::chrono::duration<double>(last-first).count();
        return sec>0?(displayed-1)/sec:0;
    }
};
struct Ended { Counts stats; BENCH(preview::Rect box{}; int zoom=0; bool ready=false; int failure=0; size_t peakBytes=0;) };
extern Ended ended; // the last playback. Only turn() and its caller use it
}
namespace player { extern const Feature feature; }
