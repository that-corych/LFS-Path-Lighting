#pragma once
#include <cstddef>
#include <cstdint>

namespace bridge {
struct Mask {
    uint32_t count=0;
    uint64_t xSum=0, ySum=0;
};

// Each 8x8 gather group writes two little-endian 32-bit coverage masks.
// Lanes outside the input rectangle write zero even on partial edge tiles.
inline Mask readMask(const void* source,size_t pitch,unsigned width,unsigned height,bool stats){
    Mask mask;
    for(unsigned ty=0;ty<(height+7)/8;ty++){
        auto row=reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(source)+size_t(ty)*pitch);
        for(unsigned tx=0;tx<(width+7)/8;tx++){
            for(unsigned half=0;half<2;half++){
                uint32_t bits=row[2*tx+half];
                if(bits && !stats)return {1,0,0};
                for(unsigned bit=0;bits;bit++,bits>>=1){
                    if(bits&1){
                        ++mask.count;
                        mask.xSum+=tx*8+bit%8;
                        mask.ySum+=ty*8+half*4+bit/8;
                    }
                }
            }
        }
    }
    return mask;
}
}
