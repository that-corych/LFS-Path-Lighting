// Acceleration-structure construction adapted from Skynizz/URTI, MIT.
#include "bridge.hpp"
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <stdexcept>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include "path_cs.h"
using Microsoft::WRL::ComPtr;
#define CHECK(x) do { HRESULT checkedResult=(x); if(FAILED(checkedResult)){std::fprintf(stderr,"%s: %08lx\n",#x,checkedResult);throw std::runtime_error(#x);} } while(0)
ComPtr<ID3D12Resource> Buffer(ID3D12Device* device, uint64_t size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, bool uav = false)
{
    D3D12_HEAP_PROPERTIES heap = { type };
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size ? size : 16;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    ComPtr<ID3D12Resource> r;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)));
    return r;
}

void UavBarrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    list->ResourceBarrier(1, &b);
}

struct Constants {
    unsigned width,height,frame,directOnly;
    float a,b,p00,p11,sunDir[4],sunRGB[4],skyRGB[4],up[4];
    unsigned fullWidth,fullHeight,sampleX,sampleY;
};
static_assert(sizeof(Constants)==112);

struct Renderer {
    ComPtr<ID3D12Device5> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList4> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12RootSignature> rs;
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12Resource> vb,blas,scratch,tlas,tscratch,instances,depth,material,dummy,out,scratchOutput,readback,constants;
    HANDLE event=nullptr;
    UINT64 ticket=0;
    ~Renderer(){if(event) CloseHandle(event);}
    void grow(ComPtr<ID3D12Resource>& r,UINT64 n,D3D12_HEAP_TYPE heap,D3D12_RESOURCE_STATES state,bool uav=false){
        if(!r || r->GetDesc().Width<n) r=Buffer(device.Get(),(n+65535)&~UINT64(65535),heap,state,uav);
    }
    void upload(ComPtr<ID3D12Resource>& r,const void* src,size_t size){
        grow(r,size,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
        void* dst=nullptr; D3D12_RANGE noRead{};
        CHECK(r->Map(0,&noRead,&dst));std::memcpy(dst,src,size);r->Unmap(0,nullptr);
    }
    void setup(LUID adapterId) {
        ComPtr<IDXGIFactory4> factory; ComPtr<IDXGIAdapter1> adapter;
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        CHECK(factory->EnumAdapterByLuid(adapterId,IID_PPV_ARGS(&adapter)));
        CHECK(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&device)));
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 caps{};
        CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5,&caps,sizeof(caps)));
        if(caps.RaytracingTier<D3D12_RAYTRACING_TIER_1_1) throw std::runtime_error("DXR 1.1 unavailable on LFS adapter");
        D3D12_COMMAND_QUEUE_DESC desc{}; CHECK(device->CreateCommandQueue(&desc,IID_PPV_ARGS(&queue)));
        CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&alloc)));
        CHECK(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,alloc.Get(),nullptr,IID_PPV_ARGS(&list)));
        CHECK(list->Close());
        CHECK(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
        event=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!event) throw std::runtime_error("Fence event");
    D3D12_ROOT_PARAMETER params[20]{};
    for (unsigned i=0;i<15;++i) {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[i].Descriptor.ShaderRegister = i;
    }
    for (unsigned i=0;i<4;++i) {
        params[15+i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[15+i].Descriptor.ShaderRegister = i;
    }
    params[19].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    D3D12_ROOT_SIGNATURE_DESC rsd{20,params,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> rsBlob, rsErr;
    CHECK(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &rsErr));

    CHECK(device->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&rs)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC cpd = {};
    cpd.pRootSignature = rs.Get();
    cpd.CS = { g_path, sizeof(g_path) };

    CHECK(device->CreateComputePipelineState(&cpd, IID_PPV_ARGS(&pso)));



        std::array<unsigned char,4096> zeros{};upload(dummy,zeros.data(),zeros.size());
        grow(scratchOutput,4096,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,true);
    }
    void render(bridge::Packet& hdr) {
        const size_t pixels=size_t(hdr.width)*hdr.height, vertexCount=hdr.vertices;
        if(!vertexCount || vertexCount%3 || vertexCount>bridge::maxVertices || !pixels || hdr.bytes!=bridge::bytes(hdr.width,hdr.height)) throw std::runtime_error("Frame layout");
        const auto start=std::chrono::steady_clock::now();
        auto* payload=reinterpret_cast<unsigned char*>(&hdr+1);
        upload(vb,payload,vertexCount*16);
        upload(material,payload+vertexCount*16,pixels*16);
        CHECK(alloc->Reset());CHECK(list->Reset(alloc.Get(),nullptr));
    D3D12_RAYTRACING_GEOMETRY_DESC geom = {};
    geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geom.Triangles.VertexBuffer = { vb->GetGPUVirtualAddress(), 16 };
    geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geom.Triangles.VertexCount = UINT(vertexCount / 3 * 3);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blasIn = {};
    blasIn.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    blasIn.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    blasIn.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    blasIn.NumDescs = 1;
    blasIn.pGeometryDescs = &geom;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bi = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&blasIn, &bi);
    grow(blas,bi.ResultDataMaxSizeInBytes,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,true);
    grow(scratch,bi.ScratchDataSizeInBytes,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,true);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {};
    bd.Inputs = blasIn;
    bd.DestAccelerationStructureData = blas->GetGPUVirtualAddress();
    bd.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
    UavBarrier(list.Get(), blas.Get());

    D3D12_RAYTRACING_INSTANCE_DESC inst = {};
    inst.Transform[0][0] = inst.Transform[1][1] = inst.Transform[2][2] = 1.0f;
    inst.InstanceMask = 0xFF;
    inst.AccelerationStructure = blas->GetGPUVirtualAddress();
    upload(instances,&inst,sizeof(inst));
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasIn = {};
    tlasIn.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tlasIn.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    tlasIn.NumDescs = 1;
    tlasIn.InstanceDescs = instances->GetGPUVirtualAddress();
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO ti = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&tlasIn, &ti);
    grow(tlas,ti.ResultDataMaxSizeInBytes,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,true);
    grow(tscratch,ti.ScratchDataSizeInBytes,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,true);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td = {};
    td.Inputs = tlasIn;
    td.DestAccelerationStructureData = tlas->GetGPUVirtualAddress();
    td.ScratchAccelerationStructureData = tscratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&td, 0, nullptr);
    UavBarrier(list.Get(), tlas.Get());



        grow(out,pixels*16,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,true);
        grow(readback,pixels*16,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST);
    Constants c{};
    c.width=hdr.width;c.height=hdr.height;c.frame=hdr.frame;c.directOnly=hdr.directOnly;
    c.a=hdr.a;c.b=hdr.b;c.p00=hdr.p00;c.p11=hdr.p11;
    c.fullWidth=hdr.outWidth;c.fullHeight=hdr.outHeight;
    c.sampleX=hdr.sampleX;c.sampleY=hdr.sampleY;
    memcpy(c.sunDir,hdr.sunDir,16);memcpy(c.sunRGB,hdr.sunRGB,16);memcpy(c.skyRGB,hdr.skyRGB,16);memcpy(c.up,hdr.up,16);
    std::array<unsigned char,256> cb{};
    std::memcpy(cb.data(),&c,sizeof(c));
    upload(constants,cb.data(),cb.size());
    list->SetComputeRootSignature(rs.Get()); list->SetPipelineState(pso.Get());
    for (unsigned i=0;i<15;++i) list->SetComputeRootShaderResourceView(i,dummy->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(0,tlas->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(1,vb->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(2,material->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(14,material->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(15,out->GetGPUVirtualAddress());
    for (unsigned i=16;i<19;++i) list->SetComputeRootUnorderedAccessView(i,scratchOutput->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(19,constants->GetGPUVirtualAddress());
    list->Dispatch((c.width+7)/8,(c.height+7)/8,1);


    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = out.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1,&barrier);
    list->CopyBufferRegion(readback.Get(),0,out.Get(),0,pixels*16);
    std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter); list->ResourceBarrier(1,&barrier);
    CHECK(list->Close());
    ID3D12CommandList* lists[]{list.Get()};
    queue->ExecuteCommandLists(1,lists);

        CHECK(queue->Signal(fence.Get(),++ticket));CHECK(fence->SetEventOnCompletion(ticket,event));
        if(WaitForSingleObject(event,4000)!=WAIT_OBJECT_0) throw std::runtime_error("GPU timeout");
        CHECK(device->GetDeviceRemovedReason());
        void* mapped=nullptr;CHECK(readback->Map(0,nullptr,&mapped));
        std::memcpy(payload,mapped,pixels*16);readback->Unmap(0,nullptr);
        const auto* hits=reinterpret_cast<const float*>(payload);
        uint32_t count=0,secondary=0;
        for(size_t i=0;i<pixels;i++){uint32_t packed;memcpy(&packed,hits+i*4+3,4);count+=hits[i*4]>0;secondary+=(packed>>24)&1;}
        hdr.secondaryHits=secondary;
        hdr.hitCount=count;hdr.ms=std::chrono::duration<float,std::milli>(std::chrono::steady_clock::now()-start).count();
        hdr.completed=hdr.frame;
    }
};
#include "ngx.hpp"
int wmain(int argc,wchar_t** argv){
    if(argc!=3) return 2;
    std::wstring name=argv[1];
    bridge::Handles h;
    h.mapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name.c_str());
    h.request=OpenEventW(SYNCHRONIZE,FALSE,(name+L"-req").c_str());
    h.response=OpenEventW(EVENT_MODIFY_STATE,FALSE,(name+L"-done").c_str());
    h.stop=OpenEventW(SYNCHRONIZE,FALSE,(name+L"-stop").c_str());
    h.process=OpenProcess(SYNCHRONIZE,FALSE,wcstoul(argv[2],nullptr,10));
    if(!h.mapping||!h.request||!h.response||!h.stop||!h.process){h.close();return 1;}
    h.packet=static_cast<bridge::Packet*>(MapViewOfFile(h.mapping,FILE_MAP_ALL_ACCESS,0,0,0));
    if(!h.packet || h.packet->protocol!=bridge::version){h.close();return 1;}
    int rc=0;
    try{
        Renderer gpu; gpu.setup(h.packet->adapter);Reconstruction ngx(gpu);
        SetEvent(h.response);
        HANDLE waits[]={h.stop,h.process,h.request};
        while(WaitForMultipleObjects(3,waits,FALSE,INFINITE)==WAIT_OBJECT_0+2){
            if(h.packet->phase==0)gpu.render(*h.packet);else ngx.evaluate(*h.packet);SetEvent(h.response);
        }
    }catch(const std::exception& error){FILE* file=_wfopen(L"LfsPathNGX-error.log",L"a");if(file){fprintf(file,"frame=%u phase=%u result=%08x error=%s\n",h.packet->frame,h.packet->phase,h.packet->ngxResult,error.what());fclose(file);}h.packet->status=1;SetEvent(h.response);rc=1;}
    h.close();return rc;
}





