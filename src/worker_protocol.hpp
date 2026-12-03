#pragma once
#include <cstdint>

namespace bridge {
enum Phase : uint32_t { Trace, Evaluate, Configure };

// A new worker must open its own generation of surfaces before it can trace.
// Only the frame just traced may be evaluated with those surfaces.
class RequestOrder {
    Phase expected=Configure;
    uint32_t tracedFrame=0;
public:
    bool accept(uint32_t phase,uint32_t frame,bool ngx){
        if(phase!=expected || (phase==Evaluate && frame!=tracedFrame))return false;
        if(phase==Trace)tracedFrame=frame;
        expected=phase==Trace && ngx?Evaluate:Trace;
        return true;
    }
};

enum class Startup { Device, Features, Ready };
enum class Poll { Pending, Completed, Failed };
enum class StartupAction { Wait, Configure, Render, RetrySpatial, Stop };

inline StartupAction advanceStartup(Startup& stage,Poll poll,double elapsedMs,bool wantsNgx){
    if(stage==Startup::Ready)return StartupAction::Render;
    const bool features=stage==Startup::Features;
    if(poll==Poll::Pending && elapsedMs<(features?60000:5000))return StartupAction::Wait;
    if(poll!=Poll::Completed)return features && wantsNgx?StartupAction::RetrySpatial:StartupAction::Stop;
    if(features){
        stage=Startup::Ready;
        return StartupAction::Render;
    }
    stage=Startup::Features;
    return StartupAction::Configure;
}
}
