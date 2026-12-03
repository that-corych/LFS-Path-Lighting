// Run from a test directory with the matching x64 worker on a Windows DXR 1.1 GPU.
// cl /std:c++17 /EHsc /DNOMINMAX worker_smoke.cpp d3d11.lib dxgi.lib
#include "../src/bridge.hpp"
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <vector>

using Microsoft::WRL::ComPtr;
#define REQUIRE(x) do { if(!(x))throw std::runtime_error(#x); } while(0)

struct Session : bridge::Handles {
    std::wstring name;
    Session(unsigned sequence){
        name=L"Local\\LfsBridgeTest-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(sequence);
        mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,DWORD(bridge::bytes()),name.c_str());
        request=CreateEventW(nullptr,FALSE,FALSE,(name+L"-req").c_str());
        response=CreateEventW(nullptr,FALSE,FALSE,(name+L"-done").c_str());
        stop=CreateEventW(nullptr,TRUE,FALSE,(name+L"-stop").c_str());
        REQUIRE(mapping && request && response && stop);
        packet=static_cast<bridge::Packet*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,bridge::bytes()));
        REQUIRE(packet);
        *packet={};packet->protocol=bridge::version;packet->bytes=DWORD(bridge::bytes());
    }
    void launch(const std::filesystem::path& exe,DWORD parent=GetCurrentProcessId()){
        std::wstring args=L"\""+exe.wstring()+L"\" "+name+L" "+std::to_wstring(parent);
        STARTUPINFOW si{sizeof(si)};PROCESS_INFORMATION pi{};
        REQUIRE(CreateProcessW(exe.c_str(),args.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi));
        process=pi.hProcess;CloseHandle(pi.hThread);
    }
    ~Session(){
        SetEvent(stop);
        if(process)WaitForSingleObject(process,5000);
        close();
    }
    void reply(){
        HANDLE waits[]={response,process};
        REQUIRE(WaitForMultipleObjects(2,waits,FALSE,6000)==WAIT_OBJECT_0);
    }
    void send(bridge::Phase phase){
        packet->phase=phase;
        REQUIRE(SetEvent(request));
        reply();
    }
    void exited(DWORD expected){
        REQUIRE(WaitForSingleObject(process,6000)==WAIT_OBJECT_0);
        DWORD code;REQUIRE(GetExitCodeProcess(process,&code) && code==expected);
    }
    uint32_t transfer(ID3D11Texture2D* tex){
        ComPtr<IDXGIResource1> dx;REQUIRE(SUCCEEDED(tex->QueryInterface(IID_PPV_ARGS(&dx))));
        HANDLE local{},remote{};
        REQUIRE(SUCCEEDED(dx->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ|DXGI_SHARED_RESOURCE_WRITE,nullptr,&local)));
        BOOL ok=DuplicateHandle(GetCurrentProcess(),local,process,&remote,0,FALSE,DUPLICATE_SAME_ACCESS);
        CloseHandle(local);REQUIRE(ok);
        return uint32_t(uintptr_t(remote));
    }
};

// Keep a real process handle alive and let this stand-in for LFS exit while
// the worker is in its request loop. The test itself can then inspect the exit code.
struct Parent {
    PROCESS_INFORMATION process{};
    Parent(){
        wchar_t self[32768]{};
        REQUIRE(GetModuleFileNameW(nullptr,self,32768));
        std::wstring args=L"\""+std::wstring(self)+L"\" --parent";
        STARTUPINFOW si{sizeof(si)};
        REQUIRE(CreateProcessW(self,args.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED,nullptr,nullptr,&si,&process));
    }
    void finish(){ResumeThread(process.hThread);}
    ~Parent(){
        finish();WaitForSingleObject(process.hProcess,5000);
        CloseHandle(process.hThread);CloseHandle(process.hProcess);
    }
};

void trace(const std::filesystem::path& exe,unsigned width,unsigned height,bool badPhase){
    Session s(width);
    ComPtr<IDXGIFactory6> factory;ComPtr<IDXGIAdapter1> adapter;
    REQUIRE(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    REQUIRE(SUCCEEDED(factory->EnumAdapterByGpuPreference(0,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,IID_PPV_ARGS(&adapter))));
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&dev,nullptr,&ctx)));
    DXGI_ADAPTER_DESC1 adapterDesc{};REQUIRE(SUCCEEDED(adapter->GetDesc1(&adapterDesc)));
    auto& p=*s.packet;p.adapter=adapterDesc.AdapterLuid;
    p.outWidth=p.width=width;p.outHeight=p.height=height;
    p.quality=bridge::Quality::Native;p.mode=0;
    Parent parent;
    s.launch(exe,parent.process.dwProcessId);s.reply();REQUIRE(!p.status);

    using Pixel=std::array<uint32_t,4>;
    std::vector<Pixel> input(width*height);
    for(size_t i:{size_t(0),size_t(width-1),input.size()-1})
        input[i]={0x3f000000,1+1024+2048*1024,0,255}; // Local red light decodes to 31.
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=width;desc.Height=height;desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R32G32B32A32_UINT;
    desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED;
    ComPtr<ID3D11Texture2D> guide,hits,read;
    D3D11_SUBRESOURCE_DATA data{input.data(),width*16,0};
    REQUIRE(SUCCEEDED(dev->CreateTexture2D(&desc,&data,&guide)));
    REQUIRE(SUCCEEDED(dev->CreateTexture2D(&desc,nullptr,&hits)));
    p.sharedGuide=s.transfer(guide.Get());p.sharedHits=s.transfer(hits.Get());
    desc.BindFlags=desc.MiscFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(dev->CreateTexture2D(&desc,nullptr,&read)));
    // A CPU staging map alone orders access to its source. Use an explicit
    // DX11 event for all prior commands before handing either surface to DX12.
    ComPtr<ID3D11Query> ready;
    D3D11_QUERY_DESC query{D3D11_QUERY_EVENT,0};
    REQUIRE(SUCCEEDED(dev->CreateQuery(&query,&ready)));
    ctx->End(ready.Get());ctx->Flush();
    auto until=GetTickCount64()+4000;
    HRESULT hr;
    while((hr=ctx->GetData(ready.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH))==S_FALSE){
        REQUIRE(GetTickCount64()<until);SwitchToThread();
    }
    REQUIRE(hr==S_OK);
    s.send(bridge::Configure);REQUIRE(!p.status);

    float triangle[12]={1000,1000,1,0, 1001,1000,1,0, 1000,1001,1,0};
    std::memcpy(&p+1,triangle,sizeof(triangle));p.vertices=3;
    p.p00=p.p11=p.b=1;p.sunDir[2]=p.up[2]=1;p.sampleX=p.sampleY=6;p.directOnly=1;
    p.profile=1;
    for(unsigned frame:{1u,2u}){
        p.frame=frame;p.collectStats=(frame==1);p.completed=~frame;
        s.send(bridge::Trace);REQUIRE(!p.status && p.completed==frame);
        if(p.collectStats)REQUIRE(p.hitCount==3 && p.secondaryHits==0);
    }
    ctx->CopyResource(read.Get(),hits.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};REQUIRE(SUCCEEDED(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped)));
    bool valid=true;
    for(unsigned y=0;y<height;y++){
        auto row=reinterpret_cast<const Pixel*>(static_cast<const BYTE*>(mapped.pData)+size_t(y)*mapped.RowPitch);
        for(unsigned x=0;x<width;x++){
            const auto& pixel=row[x];
            if(input[y*width+x][1])valid&=pixel[0]==0x41f80000 && !pixel[1] && !pixel[2] && pixel[3]!=0;
            else valid&=pixel==Pixel{};
        }
    }
    ctx->Unmap(read.Get(),0);REQUIRE(valid);
    if(badPhase){
        s.send(bridge::Evaluate);REQUIRE(p.status);s.exited(1);
    }else{
        parent.finish();s.exited(0);
    }
}

int wmain(int argc,wchar_t** argv){
    if(argc==2 && std::wstring(argv[1])==L"--parent")return 0;
    if(argc!=2){std::puts("Usage: worker_smoke.exe <path to LfsPathRenderer.exe>");return 2;}
    try{
        auto exe=std::filesystem::absolute(argv[1]);
        { Session s(0);s.packet->protocol--;s.launch(exe);s.exited(1); }
        { Session s(1);REQUIRE(SetEvent(s.stop));s.launch(exe);s.exited(0); }
        trace(exe,9,13,true);
        trace(exe,17,7,false);
        std::puts("Passed protocol, shared DXR output, failed request, fresh worker and exit checks.");
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"Failed: %s\n",e.what());return 1;}
}
