// Portable regression tests. Compile with assertions enabled.
#include "../src/guide.hpp"
#include "../src/reconstruction_history.hpp"
#include "../src/worker_protocol.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

using namespace bridge;

void checkMask(unsigned width,unsigned height,unsigned pattern){
    unsigned cols=(width+7)/8, rows=(height+7)/8, stride=cols*2+5;
    std::vector<uint32_t> tiles(stride*rows,0xffffffff); // Poison row padding.
    for(unsigned ty=0;ty<rows;ty++)std::fill_n(&tiles[ty*stride],2*cols,0);
    Mask expected;
    for(unsigned y=0;y<height;y++)for(unsigned x=0;x<width;x++){
        bool covered=pattern==1 || (pattern==2 && (13*x+7*y)%37==0) ||
            (pattern==3 && x==width-1 && y==height-1);
        if(!covered)continue;
        unsigned lane=(y%8)*8+x%8;
        tiles[(y/8)*stride+(x/8)*2+lane/32]|=uint32_t(1)<<(lane%32);
        ++expected.count;expected.xSum+=x;expected.ySum+=y;
    }
    auto stats=readMask(tiles.data(),stride*4,width,height,true);
    assert(stats.count==expected.count && stats.xSum==expected.xSum && stats.ySum==expected.ySum);
    auto quick=readMask(tiles.data(),stride*4,width,height,false);
    assert(bool(quick.count)==bool(expected.count));
}

void checkWorker(){
    using Action=StartupAction;
    Startup stage=Startup::Device;
    assert(advanceStartup(stage,Poll::Pending,4999,true)==Action::Wait);
    assert(advanceStartup(stage,Poll::Pending,5000,true)==Action::Stop);
    assert(advanceStartup(stage,Poll::Failed,1,true)==Action::Stop);
    assert(advanceStartup(stage,Poll::Completed,7,true)==Action::Configure);
    assert(advanceStartup(stage,Poll::Pending,59999,true)==Action::Wait);
    assert(advanceStartup(stage,Poll::Pending,60000,true)==Action::RetrySpatial);
    assert(advanceStartup(stage,Poll::Failed,5,true)==Action::RetrySpatial);

    // Every retry and mode change starts another device and a fresh packet.
    for(bool ngx:{false,true,false,true}){
        stage=Startup::Device;
        assert(advanceStartup(stage,Poll::Completed,8,ngx)==Action::Configure);
        if(!ngx)assert(advanceStartup(stage,Poll::Failed,3,false)==Action::Stop);
        assert(advanceStartup(stage,Poll::Completed,80,ngx)==Action::Render);
        assert(stage==Startup::Ready);
        RequestOrder requests;
        assert(!requests.accept(Trace,0,ngx));
        assert(!requests.accept(Evaluate,0,ngx));
        assert(requests.accept(Configure,0,ngx));
        assert(!requests.accept(Configure,0,ngx));
        for(unsigned frame:{0u,1u,37u}){
            assert(requests.accept(Trace,frame,ngx));
            if(ngx){
                assert(!requests.accept(Trace,frame+1,ngx));
                assert(!requests.accept(Evaluate,frame-1,ngx));
                assert(requests.accept(Evaluate,frame,ngx));
            }
            assert(!requests.accept(Evaluate,frame,ngx));
        }
    }
}

void checkHistory(){
    ReconstructionHistory history;
    assert(history.needsReset(1,16,false));
    history.completed(1,16);
    assert(!history.needsReset(2,110,false)); // 9 FPS
    history.completed(2,110);
    for(unsigned frame=3;frame<=8;frame++){
        assert(!history.needsReset(frame,210,false)); // sustained 4.8 FPS
        history.completed(frame,210);
    }
    assert(history.needsReset(9,501,false));  // pause
    assert(history.needsReset(9,200,true));   // cut or resume after F8
    assert(history.needsReset(11,200,false)); // skipped frame
    ReconstructionHistory slow;
    unsigned baselineResets=0, changedResets=0;
    for(unsigned frame=1;frame<=120;frame++){
        float delta=frame==1?16.f:210.f;
        baselineResets+=frame==1 || delta>200.f;
        changedResets+=slow.needsReset(frame,delta,frame==1);
        slow.completed(frame,delta);
    }
    assert(baselineResets==120 && changedResets==2);
    std::printf("120-frame simulated cadence, 210 ms: baseline resets=%u, changed resets=%u\n",
        baselineResets,changedResets);
    ReconstructionHistory nextQuality;
    assert(nextQuality.needsReset(9,200,false));
}

int main(){
    for(unsigned pattern=0;pattern<4;pattern++){
        checkMask(1,1,pattern);
        checkMask(9,13,pattern);
        checkMask(1996,836,pattern); // Balanced at 3440x1440
        checkMask(3440,1440,pattern);
    }
    checkWorker();
    checkHistory();
    std::puts("Passed coverage, startup/retry, request ordering and denoiser history checks.");
}
