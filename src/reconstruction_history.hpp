#pragma once
#include <algorithm>
#include <cstdint>

namespace bridge {
class ReconstructionHistory {
    bool valid=false;
    uint32_t previous=0;
    float previousMs=16;
public:
    bool needsReset(uint32_t frame,float intervalMs,bool cameraCut) const {
        // At five rendered FPS an ordinary consecutive frame is already 200 ms.
        // Keep history through sustained low cadence; discard it after a pause.
        const float gapMs=std::clamp(previousMs*2,200.f,500.f);
        return !valid || cameraCut || frame!=previous+1 || intervalMs>gapMs;
    }
    void completed(uint32_t frame,float intervalMs){
        valid=true;
        previous=frame;
        previousMs=intervalMs;
    }
};
}
