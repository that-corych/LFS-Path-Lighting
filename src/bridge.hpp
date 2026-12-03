#pragma once
#include <windows.h>
#include "worker_protocol.hpp"
#include <cstdint>
#include <string>
#include <algorithm>
namespace bridge {
// Surface normals in v7 already face the camera-side triangle hemisphere.
constexpr uint32_t version=8, maxVertices=1800000;
enum class Quality : uint32_t { UltraPerformance, Performance, Balanced, QualityMode, Native };
struct Packet {
    uint32_t protocol, bytes, width, height, vertices, frame, completed, status;
    float a,b,p00,p11;
    uint32_t hitCount;
    float ms;
    LUID adapter;
    float sunDir[4],sunRGB[4],skyRGB[4],up[4];
    uint32_t secondaryHits, directOnly;
    uint32_t mode,phase,ngxResult,reconstructed,outWidth,outHeight,resetHistory,shared[8];
    float jitter[2],view[16],projection[16];
    uint32_t sampleX,sampleY;
    Quality quality;
    uint32_t sharedGuide, sharedHits, collectStats, profile;
    float uploadMs, traceFenceMs, ngxFenceMs, ngxIntervalMs;
    float buildGpuMs, traceGpuMs, ngxGpuMs;
};
static_assert(sizeof(Packet)==388);
constexpr size_t bytes() { return sizeof(Packet)+size_t(maxVertices)*16; }
struct Handles {
    HANDLE mapping=nullptr, request=nullptr, response=nullptr, stop=nullptr, process=nullptr;
    Packet* packet=nullptr;
    void close() {
        if(packet) UnmapViewOfFile(packet);
        for(HANDLE h:{mapping,request,response,stop,process}) if(h) CloseHandle(h);
        packet=nullptr; mapping=request=response=stop=process=nullptr;
    }
};
}

