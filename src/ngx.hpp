#pragma once
#include <d3d11.h>
#include <filesystem>
#include "nvsdk_ngx.h"
#include "nvsdk_ngx_helpers_dlssd_d3d.h"

struct Reconstruction {
    Renderer& gpu;
    explicit Reconstruction(Renderer& r):gpu(r){}
    ComPtr<ID3D12Resource> textures[8];
    void begin(){CHECK(gpu.alloc->Reset());CHECK(gpu.list->Reset(gpu.alloc.Get(),nullptr));}
    void submit(){
        CHECK(gpu.list->Close());ID3D12CommandList* lists[]={gpu.list.Get()};gpu.queue->ExecuteCommandLists(1,lists);
        CHECK(gpu.queue->Signal(gpu.fence.Get(),++gpu.ticket));CHECK(gpu.fence->SetEventOnCompletion(gpu.ticket,gpu.event));
        if(WaitForSingleObject(gpu.event,15000)!=WAIT_OBJECT_0)throw std::runtime_error("NGX GPU completion");
        CHECK(gpu.device->GetDeviceRemovedReason());
    }
    void transition(bool before){
        D3D12_RESOURCE_BARRIER barriers[8]{};
        for(int i=0;i<8;i++){auto& b=barriers[i].Transition;b.pResource=textures[i].Get();b.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;b.StateBefore=D3D12_RESOURCE_STATE_COMMON;b.StateAfter=i==7?D3D12_RESOURCE_STATE_UNORDERED_ACCESS:D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;if(!before)std::swap(b.StateBefore,b.StateAfter);}
        gpu.list->ResourceBarrier(8,barriers);
    }
    NVSDK_NGX_Parameter* params=nullptr;
    NVSDK_NGX_Handle* feature=nullptr;
    bool initialized=false, sr=false;
    unsigned last=0;
    std::chrono::steady_clock::time_point lastTime;
    void require(NVSDK_NGX_Result result, bridge::Packet& p) {
        p.ngxResult=unsigned(result);
        if(NVSDK_NGX_FAILED(result))throw std::runtime_error("NGX feature failed");
    }
    void setup(bridge::Packet& p) {
        auto folder=std::filesystem::current_path()/L"LfsPathNGX";
        const wchar_t* search=folder.c_str();
        NVSDK_NGX_FeatureCommonInfo info{};info.PathListInfo={&search,1};
        require(NVSDK_NGX_D3D12_Init_with_ProjectID("9dc95f5e-399a-4916-a88b-b6e5f9742995",NVSDK_NGX_ENGINE_TYPE_CUSTOM,"LFS-Path-1",search,gpu.device.Get(),&info),p);
        initialized=true;
        require(NVSDK_NGX_D3D12_GetCapabilityParameters(&params),p);
        for(unsigned i=0;i<8;i++){HANDLE shared=(HANDLE)(uintptr_t)p.shared[i];HRESULT hr=gpu.device->OpenSharedHandle(shared,IID_PPV_ARGS(&textures[i]));CloseHandle(shared);CHECK(hr);}
        int available=0;require(params->Get(p.mode==2?NVSDK_NGX_Parameter_SuperSampling_Available:NVSDK_NGX_Parameter_SuperSamplingDenoising_Available,&available),p);
        if(!available)throw std::runtime_error("NGX feature unavailable");
        begin();
        int flags=NVSDK_NGX_DLSS_Feature_Flags_IsHDR|NVSDK_NGX_DLSS_Feature_Flags_DepthInverted|NVSDK_NGX_DLSS_Feature_Flags_MVLowRes|NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
        sr=p.mode==2;
        NVSDK_NGX_PerfQuality_Value quality;
        switch(p.quality){
            case bridge::Quality::UltraPerformance: quality=NVSDK_NGX_PerfQuality_Value_UltraPerformance;break;
            case bridge::Quality::Performance: quality=NVSDK_NGX_PerfQuality_Value_MaxPerf;break;
            case bridge::Quality::Balanced: quality=NVSDK_NGX_PerfQuality_Value_Balanced;break;
            case bridge::Quality::QualityMode: quality=NVSDK_NGX_PerfQuality_Value_MaxQuality;break;
            case bridge::Quality::Native: quality=NVSDK_NGX_PerfQuality_Value_DLAA;break;
            default: throw std::runtime_error("Unknown DLSS quality");
        }
        if(sr){
            params->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,(int)NVSDK_NGX_DLSS_Hint_Render_Preset_M);
            NVSDK_NGX_DLSS_Create_Params c{}; c.Feature={p.width,p.height,p.outWidth,p.outHeight,quality};c.InFeatureCreateFlags=flags;
            require(NGX_D3D12_CREATE_DLSS_EXT(gpu.list.Get(),1,1,&feature,params,&c),p);
        }else{
            NVSDK_NGX_DLSSD_Create_Params c{};c.InWidth=p.width;c.InHeight=p.height;c.InTargetWidth=p.outWidth;c.InTargetHeight=p.outHeight;
            c.InPerfQualityValue=quality;c.InFeatureCreateFlags=flags;c.InRoughnessMode=NVSDK_NGX_DLSS_Roughness_Mode_Packed;c.InUseHWDepth=NVSDK_NGX_DLSS_Depth_Type_HW;
            require(NGX_D3D12_CREATE_DLSSD_EXT(gpu.list.Get(),1,1,&feature,params,&c),p);
        }
    }
    void evaluate(bridge::Packet& p) {
        if(!feature){setup(p);submit();}begin();transition(true);
        auto now=std::chrono::steady_clock::now();
        float delta=last?std::chrono::duration<float,std::milli>(now-lastTime).count():16.f;
        bool reset=p.resetHistory||last+1!=p.frame||delta>200.f;
        if(sr){
            NVSDK_NGX_D3D12_DLSS_Eval_Params e{};e.Feature.pInColor=textures[0].Get();e.Feature.pInOutput=textures[7].Get();
            e.pInDepth=textures[1].Get();e.pInMotionVectors=textures[2].Get();e.InRenderSubrectDimensions={p.width,p.height};e.InJitterOffsetX=p.jitter[0];e.InJitterOffsetY=p.jitter[1];e.InMVScaleX=e.InMVScaleY=1;e.InReset=reset;e.InPreExposure=e.InExposureScale=1;
            require(NGX_D3D12_EVALUATE_DLSS_EXT(gpu.list.Get(),feature,params,&e),p);
        }else{
            NVSDK_NGX_D3D12_DLSSD_Eval_Params e{};e.pInColor=textures[0].Get();e.pInDepth=textures[1].Get();e.pInMotionVectors=textures[2].Get();e.pInDiffuseAlbedo=textures[3].Get();
            e.pInSpecularAlbedo=textures[4].Get();e.pInNormals=textures[5].Get();e.pInSpecularHitDistance=textures[6].Get();e.pInOutput=textures[7].Get();
            e.InRenderSubrectDimensions={p.width,p.height};e.InJitterOffsetX=p.jitter[0];e.InJitterOffsetY=p.jitter[1];e.InMVScaleX=e.InMVScaleY=1;e.InReset=reset;e.InPreExposure=e.InExposureScale=1;
            alignas(16) float view[16],projection[16];memcpy(view,p.view,64);memcpy(projection,p.projection,64);e.pInWorldToViewMatrix=view;e.pInViewToClipMatrix=projection;e.InFrameTimeDeltaInMsec=delta;
            require(NGX_D3D12_EVALUATE_DLSSD_EXT(gpu.list.Get(),feature,params,&e),p);
        }
        transition(false);submit();last=p.frame;lastTime=now;p.reconstructed=p.frame;
    }
    ~Reconstruction(){
        if(feature)NVSDK_NGX_D3D12_ReleaseFeature(feature);
        if(params)NVSDK_NGX_D3D12_DestroyParameters(params);
        if(initialized)NVSDK_NGX_D3D12_Shutdown1(gpu.device.Get());
    }
};


