#include "bridge.hpp"
#include "shaders.hpp"
#include "surface_source.hpp"
#include "prepare.hpp"
#include "stability.hpp"
#include <imgui.h>
#include <reshade.hpp>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>
using Microsoft::WRL::ComPtr;
namespace fs=std::filesystem;
namespace api=reshade::api;
using Clock=std::chrono::steady_clock;
static_assert(sizeof(void*)==4);
extern "C" __declspec(dllexport) const char* NAME="LFS Path Lighting";
extern "C" __declspec(dllexport) const char* DESCRIPTION="Live DX11 geometry to a dedicated DXR 1.1 renderer for local LFS sessions.";
namespace {
fs::path game, moduleDir;
struct QualityOption{const char* key;const char* label;UINT numerator,denominator;};
constexpr QualityOption qualityOptions[]={
    {"UltraPerformance","Ultra Performance",1,3},{"Performance","Performance",1,2},
    {"Balanced","Balanced",58,100},{"Quality","Quality",2,3},{"Native","Native (DLAA)",1,1}
};
bridge::Quality requestedQuality=bridge::Quality::Performance;
bool qualitySaveFailed=false;
fs::path qualityFile(){return game/"LfsPathNGX"/"settings.ini";}
bridge::Quality savedQuality(){
    char name[32]{};
    GetPrivateProfileStringA("DLSS","Quality","Performance",name,sizeof(name),qualityFile().string().c_str());
    for(unsigned i=0;i<std::size(qualityOptions);i++)if(!_stricmp(name,qualityOptions[i].key))return bridge::Quality(i);
    return bridge::Quality::Performance;
}
FILE* logFile=nullptr;
template<class... A> void note(const char* fmt,A... args){
    if(!logFile && !game.empty()) logFile=_wfopen((game/L"LfsPathLighting.log").c_str(),L"w");
    if(logFile){std::fprintf(logFile,fmt,args...);std::fputc('\n',logFile);std::fflush(logFile);}
}
#define CHECK(x) do{HRESULT checkedResult=(x);if(FAILED(checkedResult)){note("%s returned %08lx",#x,checkedResult);throw std::runtime_error(#x);}}while(0)
uint64_t digest(const BYTE* data,size_t n,uint64_t h=14695981039346656037ull){
    for(size_t i=0;i<n;++i){h^=data[i];h*=1099511628211ull;}return h;
}
uint32_t u32(const BYTE* p){uint32_t v;std::memcpy(&v,p,4);return v;}
std::unordered_map<uint64_t,UINT> sceneShaders;
std::unordered_map<uintptr_t,UINT> materialTypes;
bool databaseLoaded=false;
void readDatabase(){
    for(unsigned i=48;i<64;i++){
        std::ifstream f(game/"bin"/"shaders15"/("ps_"+std::to_string(i)+".cso"),std::ios::binary);
        std::vector<BYTE> b{std::istreambuf_iterator<char>(f),{}};
        if(!b.empty())sceneShaders[digest(b.data(),b.size())]=i;
    }
    note("Loaded %zu LFS scene shaders",sceneShaders.size());
}
ComPtr<ID3DBlob> compile(const char* code,const char* entry,const char* target,bool multi=false){
    D3D_SHADER_MACRO defs[]={{"MULTI","1"},{nullptr,nullptr}};
    ComPtr<ID3DBlob> blob,error;
    const std::string source = std::string(surfaceSource) + "\n" + code;
    HRESULT hr=D3DCompile(source.data(),source.size(),nullptr,multi?defs:nullptr,nullptr,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&error);
    if(FAILED(hr)&&error)note("%s",(char*)error->GetBufferPointer());CHECK(hr);return blob;
}
struct Render {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx,deferred;
    unsigned w=0,h=0,samples=0,quality=0,frame=0,verts=0,draws=0,paintDraws=0,dropped=0;
    unsigned witness=0,goodFrames=0;
    ULONGLONG lastWitness=0;
        bool enabled=true, directOnly=false;
    bridge::Quality selectedQuality;
    UINT scaled(UINT dimension)const{
        const auto& option=qualityOptions[unsigned(selectedQuality)];
        return std::max(1u,(dimension*option.numerator+option.denominator-1)/option.denominator);
    }
    UINT lw()const{return scaled(w);} UINT lh()const{return scaled(h);}
    struct Phase{UINT phase[2],size[2];float basis[3][4],rotation[3][4],lens[4];} phase{};
    Phase priorPhase{}; float priorView[16]{}; ComPtr<ID3D11Texture2D> previousNative;ComPtr<ID3D11ShaderResourceView> previousNativeSRV;
    UINT lastRendered=0;
    ComPtr<ID3D11PixelShader> stabilize;
    ComPtr<ID3D11ShaderResourceView> stableSRV,historySRV[2],spatialSRV;
    ComPtr<ID3D11RenderTargetView> stableRT,historyRT[2];
    unsigned historyIndex=0;
    ComPtr<ID3D11Buffer> phaseCB;
    ComPtr<ID3D11ComputeShader> prepareCS;
    ComPtr<ID3D11Texture2D> sharedTextures[8];
    HANDLE sharedIds[8]{}; bool spatialOnly=false,restartWorker=false; ComPtr<ID3D11ShaderResourceView> ngxOutput;
    ComPtr<ID3D11UnorderedAccessView> sharedUAV[7],motionUAV;
    ComPtr<ID3D11ShaderResourceView> motionSRV,resolvedDepthSRV;
    ComPtr<ID3D11Query> ready;
    struct History{ComPtr<ID3D11Buffer> matrix;UINT frame=0;};
    std::unordered_map<uint64_t,History> histories;
    ComPtr<ID3D11GeometryShader> geometry;
    ComPtr<ID3D11Buffer> readLight,kindBuffer;
    ComPtr<ID3D11RenderTargetView> baseRT,localRT,sunRT;
    ComPtr<ID3D11ShaderResourceView> baseSRV,localSRV,sunSRV,opaqueSRV,guideSRV;
    ComPtr<ID3D11UnorderedAccessView> opaqueUAV;
    bool projectionQueued=false,failed=false,finished=false,verify=false,recordVideo=false;
    bool readyForTone=false,replacedDraw=false,savePair=false;
    fs::path captureDir;
    std::unordered_set<uintptr_t> backs;
    ComPtr<ID3D11Texture2D> activeDepth,depthCopy,paint,gather,readGather,scene,composed,hits,readColor;
    ComPtr<ID3D11ShaderResourceView> depthSRV,paintSRV,sceneSRV,hitSRV;
    ComPtr<ID3D11RenderTargetView> paintRT,outRT;
    ComPtr<ID3D11UnorderedAccessView> gatherUAV;
    ComPtr<ID3D11Buffer> stream,readStream,readProjection;
    ComPtr<ID3D11DepthStencilState> markerDepthState;
    ComPtr<ID3D11DepthStencilView> markerDepth;
    ComPtr<ID3D11ShaderResourceView> markerDepthSRV;
    ComPtr<ID3D11ShaderResourceView> litSRV,bareSRV,surfaceSRV,correctedSRV,blackSRV;
    ComPtr<ID3D11RenderTargetView> litRT,bareRT;
    ComPtr<ID3D11UnorderedAccessView> surfaceUAV;
    ComPtr<ID3D11PixelShader> marker,combine;
    ComPtr<ID3D11VertexShader> tri;
    ComPtr<ID3D11ComputeShader> gatherCS;
    ComPtr<ID3D11SamplerState> sampler;
    bridge::Handles ipc;
    DXGI_FORMAT fmt=DXGI_FORMAT_UNKNOWN;
    Render(ID3D11Device* device,bridge::Quality qualityMode):dev(device),selectedQuality(qualityMode){
        dev->GetImmediateContext(&ctx);CHECK(dev->CreateDeferredContext(0,&deferred));
        auto b=compile(maskSource,"main","ps_5_0"); CHECK(dev->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&marker));
        b=compile(compositeSource,"vs","vs_5_0");CHECK(dev->CreateVertexShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&tri));
        b=compile(compositeSource,"ps","ps_5_0");CHECK(dev->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&combine));
        D3D11_DEPTH_STENCIL_DESC depthState{};
        depthState.DepthEnable=TRUE;depthState.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;
        depthState.DepthFunc=D3D11_COMPARISON_GREATER_EQUAL;
        CHECK(dev->CreateDepthStencilState(&depthState,&markerDepthState));
        D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;sd.ComparisonFunc=D3D11_COMPARISON_NEVER;
        CHECK(dev->CreateSamplerState(&sd,&sampler));
                auto filtered=compile(stabilitySource,"main","ps_5_0"); CHECK(dev->CreatePixelShader(filtered->GetBufferPointer(),filtered->GetBufferSize(),nullptr,&stabilize));
        auto prep=compile(ngxInputs,"main","cs_5_0"); CHECK(dev->CreateComputeShader(prep->GetBufferPointer(),prep->GetBufferSize(),nullptr,&prepareCS));
        D3D11_QUERY_DESC query{D3D11_QUERY_EVENT,0};CHECK(dev->CreateQuery(&query,&ready));
        D3D11_BUFFER_DESC pcb{};pcb.ByteWidth=sizeof(Phase);pcb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;CHECK(dev->CreateBuffer(&pcb,nullptr,&phaseCB));
        auto gs=compile(geometrySource,"main","gs_5_0");
        const D3D11_SO_DECLARATION_ENTRY decl[]={{0,"SV_Position",0,0,3,0},{0,"COLOR",0,0,1,0}};
        UINT stride=16;CHECK(dev->CreateGeometryShaderWithStreamOutput(gs->GetBufferPointer(),gs->GetBufferSize(),decl,2,&stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&geometry));
        D3D11_BUFFER_DESC bd{};bd.ByteWidth=16;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;CHECK(dev->CreateBuffer(&bd,nullptr,&kindBuffer));
        bd.ByteWidth=bridge::maxVertices*16;bd.BindFlags=D3D11_BIND_STREAM_OUTPUT;
        CHECK(dev->CreateBuffer(&bd,nullptr,&stream));bd.BindFlags=0;bd.Usage=D3D11_USAGE_STAGING;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        CHECK(dev->CreateBuffer(&bd,nullptr,&readStream));
        bd.ByteWidth=96;CHECK(dev->CreateBuffer(&bd,nullptr,&readLight));
        bd.ByteWidth=128;CHECK(dev->CreateBuffer(&bd,nullptr,&readProjection));
        wchar_t folder[4096]{};
        DWORD length=GetEnvironmentVariableW(L"LFS_PATH_CAPTURE_DIR",folder,4096);
        captureDir=length && length<4096 ? fs::path(folder) : game;
        verify=(captureDir!=game && fs::is_directory(captureDir)) || fs::exists(game/"LfsPathLighting.verify");
        directOnly=verify && fs::exists(captureDir/"direct-only");
        recordVideo=verify && fs::exists(captureDir/"LfsPathLighting.video");
        note("D3D11 live add-on initialized");
    }
    void stop(){
        if(ipc.stop)SetEvent(ipc.stop);
        if(ipc.process)WaitForSingleObject(ipc.process,1200);
        ipc.close();
    }
    ~Render(){stop();for(auto id:sharedIds)if(id)CloseHandle(id);}
    void startIPC(){
        stop();
        const auto size=bridge::bytes(lw(),lh());
        std::wstring name=L"Local\\LfsPathLighting-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
        ipc.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,DWORD(size),name.c_str());
        ipc.request=CreateEventW(nullptr,FALSE,FALSE,(name+L"-req").c_str());
        ipc.response=CreateEventW(nullptr,FALSE,FALSE,(name+L"-done").c_str());
        ipc.stop=CreateEventW(nullptr,TRUE,FALSE,(name+L"-stop").c_str());
        if(!ipc.mapping||!ipc.request||!ipc.response||!ipc.stop) throw std::runtime_error("IPC objects");
        ipc.packet=(bridge::Packet*)MapViewOfFile(ipc.mapping,FILE_MAP_ALL_ACCESS,0,0,size);
        if(!ipc.packet)throw std::runtime_error("IPC view");
        *ipc.packet={};ipc.packet->protocol=bridge::version;ipc.packet->bytes=DWORD(size);
        ipc.packet->width=lw();ipc.packet->height=lh();ipc.packet->outWidth=w;ipc.packet->outHeight=h;
        ipc.packet->quality=selectedQuality;
        wchar_t mode[8]{};
        GetEnvironmentVariableW(L"LFS_PATH_MODE",mode,8);ipc.packet->mode=spatialOnly||_wcsicmp(mode,L"PT")==0?0:(_wcsicmp(mode,L"SR")==0?2:1);
        ComPtr<IDXGIDevice> dx;ComPtr<IDXGIAdapter> adapter;DXGI_ADAPTER_DESC desc{};
        CHECK(dev.As(&dx));CHECK(dx->GetAdapter(&adapter));CHECK(adapter->GetDesc(&desc));ipc.packet->adapter=desc.AdapterLuid;
        const auto exe=moduleDir/L"LfsPathRenderer.exe";
        std::wstring args=L"\""+exe.wstring()+L"\" "+name+L" "+std::to_wstring(GetCurrentProcessId());
        STARTUPINFOW si{sizeof(si)};PROCESS_INFORMATION pi{};
        if(!CreateProcessW(exe.c_str(),args.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,moduleDir.c_str(),&si,&pi))throw std::runtime_error("Missing LfsPathRenderer.exe");
        CloseHandle(pi.hThread);ipc.process=pi.hProcess;
        if(ipc.packet->mode)for(int i=0;i<8;i++){HANDLE target{};if(!DuplicateHandle(GetCurrentProcess(),sharedIds[i],ipc.process,&target,0,FALSE,DUPLICATE_SAME_ACCESS))throw std::runtime_error("NGX surface transfer");ipc.packet->shared[i]=UINT(uintptr_t(target));}
        HANDLE events[]={ipc.response,ipc.process};
        if(WaitForMultipleObjects(2,events,FALSE,5000)!=WAIT_OBJECT_0||ipc.packet->status)throw std::runtime_error("DXR worker startup");
        note("Connected to x64 DXR renderer %lu, %ux%u",pi.dwProcessId,w,h);
    }
    ComPtr<ID3D11Texture2D> texture(DXGI_FORMAT format,UINT bind,UINT sample=1,UINT q=0,bool staging=false,bool low=false,bool share=false){
        D3D11_TEXTURE2D_DESC t{};t.Width=low?lw():w;t.Height=low?lh():h;t.MiscFlags=share?(D3D11_RESOURCE_MISC_SHARED|D3D11_RESOURCE_MISC_SHARED_NTHANDLE):0;t.ArraySize=t.MipLevels=1;t.SampleDesc={sample,q};
        t.Format=format;t.BindFlags=bind;t.Usage=staging?D3D11_USAGE_STAGING:D3D11_USAGE_DEFAULT;t.CPUAccessFlags=staging?D3D11_CPU_ACCESS_READ:0;
        ComPtr<ID3D11Texture2D> result;CHECK(dev->CreateTexture2D(&t,nullptr,&result));return result;
    }
    void setupDepth(unsigned n,unsigned q){
        if(samples==n && quality==q && gather)return;
        samples=n;quality=q;
        depthCopy=texture(DXGI_FORMAT_R24G8_TYPELESS,D3D11_BIND_SHADER_RESOURCE,n,q);
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};d.Format=DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        d.ViewDimension=n>1?D3D11_SRV_DIMENSION_TEXTURE2DMS:D3D11_SRV_DIMENSION_TEXTURE2D;d.Texture2D.MipLevels=1;
        CHECK(dev->CreateShaderResourceView(depthCopy.Get(),&d,depthSRV.ReleaseAndGetAddressOf()));
        paint=texture(DXGI_FORMAT_R32G32_FLOAT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,n,q);
        CHECK(dev->CreateRenderTargetView(paint.Get(),nullptr,paintRT.ReleaseAndGetAddressOf()));
        CHECK(dev->CreateShaderResourceView(paint.Get(),nullptr,paintSRV.ReleaseAndGetAddressOf()));
        auto ownDepth=texture(DXGI_FORMAT_R24G8_TYPELESS,D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE,n,q);
        D3D11_DEPTH_STENCIL_VIEW_DESC markerView{};
        markerView.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;
        markerView.ViewDimension=n>1?D3D11_DSV_DIMENSION_TEXTURE2DMS:D3D11_DSV_DIMENSION_TEXTURE2D;
        CHECK(dev->CreateDepthStencilView(ownDepth.Get(),&markerView,markerDepth.ReleaseAndGetAddressOf()));
        CHECK(dev->CreateShaderResourceView(ownDepth.Get(),&d,markerDepthSRV.ReleaseAndGetAddressOf()));
        auto layer=[&](ComPtr<ID3D11RenderTargetView>& rt,ComPtr<ID3D11ShaderResourceView>& srv){
            auto tex=texture(DXGI_FORMAT_R16G16B16A16_FLOAT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,n,q);
            CHECK(dev->CreateRenderTargetView(tex.Get(),nullptr,rt.ReleaseAndGetAddressOf()));
            CHECK(dev->CreateShaderResourceView(tex.Get(),nullptr,srv.ReleaseAndGetAddressOf()));
        };
        layer(litRT,litSRV);layer(baseRT,baseSRV);layer(localRT,localSRV);layer(sunRT,sunSRV);
        auto surface=texture(DXGI_FORMAT_R16G16B16A16_FLOAT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,1,0,false,true);
        CHECK(dev->CreateUnorderedAccessView(surface.Get(),nullptr,surfaceUAV.ReleaseAndGetAddressOf()));
        CHECK(dev->CreateShaderResourceView(surface.Get(),nullptr,surfaceSRV.ReleaseAndGetAddressOf()));
        auto native=texture(DXGI_FORMAT_R16G16B16A16_FLOAT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,1,0,false,true);
        CHECK(dev->CreateUnorderedAccessView(native.Get(),nullptr,opaqueUAV.ReleaseAndGetAddressOf()));CHECK(dev->CreateShaderResourceView(native.Get(),nullptr,opaqueSRV.ReleaseAndGetAddressOf()));
        gather=texture(DXGI_FORMAT_R32G32B32A32_UINT,D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE,1,0,false,true);
        CHECK(dev->CreateShaderResourceView(gather.Get(),nullptr,guideSRV.ReleaseAndGetAddressOf()));
        CHECK(dev->CreateUnorderedAccessView(gather.Get(),nullptr,gatherUAV.ReleaseAndGetAddressOf()));
        readGather=texture(DXGI_FORMAT_R32G32B32A32_UINT,0,1,0,true,true);
        auto motion=texture(DXGI_FORMAT_R16G16_FLOAT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,1,0,false,true);
        CHECK(dev->CreateShaderResourceView(motion.Get(),nullptr,motionSRV.ReleaseAndGetAddressOf()));CHECK(dev->CreateUnorderedAccessView(motion.Get(),nullptr,motionUAV.ReleaseAndGetAddressOf()));
        auto b=compile(gatherSource,"main","cs_5_0",n>1);
        CHECK(dev->CreateComputeShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,gatherCS.ReleaseAndGetAddressOf()));
        note("Main depth %ux%u, MSAA %u",w,h,n);
    }
    void setupColor(DXGI_FORMAT color){
        if(scene)return;
        scene=texture(color,D3D11_BIND_SHADER_RESOURCE);
        CHECK(dev->CreateShaderResourceView(scene.Get(),nullptr,&sceneSRV));
        hits=texture(DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE,1,0,false,true);
        CHECK(dev->CreateShaderResourceView(hits.Get(),nullptr,&hitSRV));
        const DXGI_FORMAT formats[]={color,DXGI_FORMAT_R32_FLOAT,DXGI_FORMAT_R16G16_FLOAT,color,color,color,DXGI_FORMAT_R32_FLOAT,color};
        for(unsigned i=0;i<8;i++){
            sharedTextures[i]=texture(formats[i],D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,1,0,false,i!=7,true);
            ComPtr<IDXGIResource1> dx;CHECK(sharedTextures[i].As(&dx));CHECK(dx->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ|DXGI_SHARED_RESOURCE_WRITE,nullptr,&sharedIds[i]));
            if(i<7)CHECK(dev->CreateUnorderedAccessView(sharedTextures[i].Get(),nullptr,&sharedUAV[i]));
        }
        CHECK(dev->CreateShaderResourceView(sharedTextures[7].Get(),nullptr,&ngxOutput));
        CHECK(dev->CreateShaderResourceView(sharedTextures[1].Get(),nullptr,&resolvedDepthSRV));
    }
    void setupSpatialColor(DXGI_FORMAT color){
        if(composed)return;
        previousNative=texture(color,D3D11_BIND_SHADER_RESOURCE);CHECK(dev->CreateShaderResourceView(previousNative.Get(),nullptr,&previousNativeSRV));
        composed=texture(color,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);CHECK(dev->CreateRenderTargetView(composed.Get(),nullptr,&outRT));CHECK(dev->CreateShaderResourceView(composed.Get(),nullptr,&spatialSRV));
        auto target=[&](ComPtr<ID3D11RenderTargetView>& rt,ComPtr<ID3D11ShaderResourceView>& srv){
            auto tex=texture(color,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
            CHECK(dev->CreateRenderTargetView(tex.Get(),nullptr,&rt));CHECK(dev->CreateShaderResourceView(tex.Get(),nullptr,&srv));
            const float zero[4]{};ctx->ClearRenderTargetView(rt.Get(),zero);
        };
        target(stableRT,stableSRV);for(int i=0;i<2;i++)target(historyRT[i],historySRV[i]);
    }
    void execute(){
        ComPtr<ID3D11CommandList> cmds;CHECK(deferred->FinishCommandList(FALSE,&cmds));ctx->ExecuteCommandList(cmds.Get(),TRUE);
    }
    void resetFrame(){
        ++frame;if(frame%120==0)for(auto it=histories.begin();it!=histories.end();)if(frame-it->second.frame>120)it=histories.erase(it);else ++it;verts=draws=paintDraws=dropped=0;projectionQueued=finished=readyForTone=savePair=false;activeDepth.Reset();
    }
    void dump(ID3D11Texture2D* source,const char* suffix){
        if(!readColor){D3D11_TEXTURE2D_DESC d{};source->GetDesc(&d);fmt=d.Format;readColor=texture(fmt,0,1,0,true);}
        ctx->CopyResource(readColor.Get(),source);
        D3D11_MAPPED_SUBRESOURCE mapped{};CHECK(ctx->Map(readColor.Get(),0,D3D11_MAP_READ,0,&mapped));
        char name[90];std::snprintf(name,sizeof(name),"LFS-PT-%08u-%s.ppm",frame,suffix);
        std::ofstream out(captureDir/name,std::ios::binary);out<<"P6\n"<<w<<" "<<h<<"\n255\n";
        std::vector<BYTE> row(size_t(w)*3);
        const bool bgra=fmt==DXGI_FORMAT_B8G8R8A8_UNORM||fmt==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        for(unsigned y=0;y<h;y++){auto* src=(const BYTE*)mapped.pData+y*mapped.RowPitch;
            for(unsigned x=0;x<w;x++){row[x*3]=src[x*4+(bgra?2:0)];row[x*3+1]=src[x*4+1];row[x*3+2]=src[x*4+(bgra?0:2)];}
            out.write((char*)row.data(),row.size());}
        ctx->Unmap(readColor.Get(),0);
    }
    void finish(ID3D11Texture2D* back);
    void capture(bool indexed,UINT n,UINT instances,UINT first,INT base,UINT firstInstance);
};
void Render::capture(bool indexed,UINT n,UINT count,UINT first,INT base,UINT firstInstance){
    if(!enabled||failed||finished||!w||!n||!count)return;
    ComPtr<ID3D11RenderTargetView> rtv;ComPtr<ID3D11DepthStencilView> dsv;
    ctx->OMGetRenderTargets(1,&rtv,&dsv);if(!rtv)return;
    ComPtr<ID3D11Resource> color;rtv->GetResource(&color);
    if(backs.count((uintptr_t)color.Get())){
        if(!indexed && paintDraws && projectionQueued){
            for(UINT slot=0;slot<8;++slot){
                ComPtr<ID3D11ShaderResourceView> src;ctx->PSGetShaderResources(slot,1,&src);if(!src)continue;
                ComPtr<ID3D11Resource> res;src->GetResource(&res);ComPtr<ID3D11Texture2D> hdr;
                if(FAILED(res.As(&hdr)))continue;
                D3D11_TEXTURE2D_DESC d{};hdr->GetDesc(&d);
                if(verify && goodFrames==0 && frame%90==0)note("Tone input slot=%u size=%ux%u format=%u samples=%u",slot,d.Width,d.Height,d.Format,d.SampleDesc.Count);
                if(d.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT || d.Width!=w || d.Height!=h || d.SampleDesc.Count!=1)continue;
                finish(hdr.Get());if(!readyForTone)break;
                ComPtr<ID3D11Texture2D> bb;CHECK(color.As(&bb));
                if(savePair){ctx->DrawInstanced(n,count,first,firstInstance);dump(bb.Get(),"before");}
                if(savePair && !spatialOnly && ipc.packet && ipc.packet->mode){ctx->PSSetShaderResources(slot,1,ngxOutput.GetAddressOf());ctx->DrawInstanced(n,count,first,firstInstance);dump(bb.Get(),"raw");}
                ctx->PSSetShaderResources(slot,1,correctedSRV.GetAddressOf());
                ctx->DrawInstanced(n,count,first,firstInstance);
                ctx->PSSetShaderResources(slot,1,src.GetAddressOf());replacedDraw=true;
                if(savePair)dump(bb.Get(),"after");
                break;
            }
        }
        return;
    }
    if(!dsv)return;
    D3D11_RENDER_TARGET_VIEW_DESC rt{};rtv->GetDesc(&rt);if(rt.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT)return;
    UINT nv=1;D3D11_VIEWPORT vp{};ctx->RSGetViewports(&nv,&vp);
    if(!nv||vp.Width!=float(w)||vp.Height!=float(h)||vp.TopLeftX!=0||vp.TopLeftY!=0)return;
    D3D11_DEPTH_STENCIL_VIEW_DESC ds{};dsv->GetDesc(&ds);if(ds.Format!=DXGI_FORMAT_D24_UNORM_S8_UINT)return;
    D3D11_PRIMITIVE_TOPOLOGY topology;ctx->IAGetPrimitiveTopology(&topology);if(topology!=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)return;
    ComPtr<ID3D11GeometryShader> oldGS;ctx->GSGetShader(&oldGS,nullptr,nullptr);if(oldGS)return;
    ComPtr<ID3D11Buffer> oldSO;ctx->SOGetTargets(1,&oldSO);if(oldSO)return;
    ComPtr<ID3D11PixelShader> oldPS;ctx->PSGetShader(&oldPS,nullptr,nullptr);
    auto found=materialTypes.find((uintptr_t)oldPS.Get());if(found==materialTypes.end())return;
    UINT kind=found->second;
    ComPtr<ID3D11BlendState> blend;float factors[4];UINT sampleMask=0;ctx->OMGetBlendState(&blend,factors,&sampleMask);
    if(blend){D3D11_BLEND_DESC b{};blend->GetDesc(&b);if(b.RenderTarget[0].BlendEnable)return;}
    ComPtr<ID3D11Buffer> transform,sh,light;ctx->VSGetConstantBuffers(3,1,&transform);ctx->VSGetConstantBuffers(9,1,&sh);ctx->PSGetConstantBuffers(1,1,&light);
    if(!transform||!sh||!light)return;
    ComPtr<ID3D11ShaderResourceView> tex;ComPtr<ID3D11SamplerState> sample;ctx->PSGetShaderResources(0,1,&tex);ctx->PSGetSamplers(0,1,&sample);if(!tex||!sample)return;
    const uint64_t added=uint64_t(n/3*3)*count;
    if(!added)return;
    bool streamDraw=added<=bridge::maxVertices-verts;
    ComPtr<ID3D11Resource> dz;dsv->GetResource(&dz);ComPtr<ID3D11Texture2D> newDepth;
    if(FAILED(dz.As(&newDepth)))return;
    if(newDepth!=activeDepth){
        D3D11_TEXTURE2D_DESC desc{};newDepth->GetDesc(&desc);
        if(desc.Width!=w||desc.Height!=h)return;
        setupDepth(desc.SampleDesc.Count,desc.SampleDesc.Quality);
        activeDepth=newDepth;verts=draws=paintDraws=0;projectionQueued=false;
        const float clear[4]{};ctx->ClearRenderTargetView(paintRT.Get(),clear);
        ctx->ClearDepthStencilView(markerDepth.Get(),D3D11_CLEAR_DEPTH,0,0);
    }
    auto drawAgain=[&](){
        if(indexed)ctx->DrawIndexedInstanced(n,count,first,base,firstInstance);
        else ctx->DrawInstanced(n,count,first,firstInstance);
    };
    if(!projectionQueued){
        D3D11_BUFFER_DESC d{},old{};transform->GetDesc(&d);readProjection->GetDesc(&old);
        if(d.ByteWidth<176)return;
        if(old.ByteWidth!=d.ByteWidth){d.BindFlags=d.MiscFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            CHECK(dev->CreateBuffer(&d,nullptr,readProjection.ReleaseAndGetAddressOf()));}
        ctx->CopyResource(readProjection.Get(),transform.Get());light->GetDesc(&d);
        if(d.ByteWidth<48)return;readLight->GetDesc(&old);
        if(old.ByteWidth!=d.ByteWidth){d.BindFlags=d.MiscFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            CHECK(dev->CreateBuffer(&d,nullptr,readLight.ReleaseAndGetAddressOf()));}
        ctx->CopyResource(readLight.Get(),light.Get());projectionQueued=true;
    }
    float features[4]={(kind==52||kind==53)?1.f:0.f,kind>=56?(kind<60?.85f:.66f):.07f,0,0};
    ctx->UpdateSubresource(kindBuffer.Get(),0,nullptr,features,0,0);
    ComPtr<ID3D11ShaderResourceView> oldTex;ComPtr<ID3D11SamplerState> oldSampler;ComPtr<ID3D11Buffer> oldKind,oldTransform;
    ctx->GSGetShaderResources(0,1,&oldTex);ctx->GSGetSamplers(0,1,&oldSampler);ctx->GSGetConstantBuffers(0,1,&oldKind);ctx->GSGetConstantBuffers(1,1,&oldTransform);
    if(streamDraw){UINT offset=verts*16;ctx->GSSetShader(geometry.Get(),nullptr,0);ctx->GSSetShaderResources(0,1,tex.GetAddressOf());ctx->GSSetSamplers(0,1,sample.GetAddressOf());
    ctx->GSSetConstantBuffers(1,1,transform.GetAddressOf());ctx->GSSetConstantBuffers(0,1,kindBuffer.GetAddressOf());ctx->SOSetTargets(1,stream.GetAddressOf(),&offset);drawAgain();
    ctx->SOSetTargets(0,nullptr,nullptr);ctx->GSSetShader(nullptr,nullptr,0);
    ctx->GSSetShaderResources(0,1,oldTex.GetAddressOf());ctx->GSSetSamplers(0,1,oldSampler.GetAddressOf());ctx->GSSetConstantBuffers(0,1,oldKind.GetAddressOf());ctx->GSSetConstantBuffers(1,1,oldTransform.GetAddressOf());
    verts+=UINT(added);++draws;}else ++dropped;
    ComPtr<ID3D11DepthStencilState> prevDepth;UINT stencil;ctx->OMGetDepthStencilState(&prevDepth,&stencil);
    ComPtr<ID3D11Buffer> vb,ib;UINT stride=0,vo=0,io=0;DXGI_FORMAT ix{};
    ctx->IAGetVertexBuffers(0,1,&vb,&stride,&vo);ctx->IAGetIndexBuffer(&ib,&ix,&io);
    UINT identity[]={UINT(uintptr_t(vb.Get())),UINT(uintptr_t(ib.Get())),first,UINT(base),n,vo,io,UINT(uintptr_t(tex.Get()))};
    auto& hist=histories[digest((const BYTE*)identity,sizeof(identity))];
    D3D11_BUFFER_DESC hd{},oldDesc{};transform->GetDesc(&hd);if(hist.matrix)hist.matrix->GetDesc(&oldDesc);
    if(!hist.matrix||hd.ByteWidth!=oldDesc.ByteWidth){hd.Usage=D3D11_USAGE_DEFAULT;hd.CPUAccessFlags=0;hd.MiscFlags=0;hd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;CHECK(dev->CreateBuffer(&hd,nullptr,hist.matrix.ReleaseAndGetAddressOf()));hist.frame=0;}
    ID3D11Buffer* previous[4]={};ctx->PSGetConstantBuffers(10,4,previous);
    ID3D11Buffer* buffers[]={transform.Get(),sh.Get(),kindBuffer.Get(),hist.frame+1==frame?hist.matrix.Get():transform.Get()};
    ID3D11RenderTargetView* mrt[]={paintRT.Get(),baseRT.Get(),localRT.Get(),sunRT.Get()};
    ctx->OMSetRenderTargets(4,mrt,markerDepth.Get());ctx->OMSetDepthStencilState(markerDepthState.Get(),0);
    ctx->OMSetBlendState(nullptr,nullptr,0xffffffff);ctx->PSSetConstantBuffers(10,4,buffers);ctx->PSSetShader(marker.Get(),nullptr,0);
    drawAgain();ctx->PSSetShader(oldPS.Get(),nullptr,0);ctx->PSSetConstantBuffers(10,4,previous);
    for(auto* cb:previous)if(cb)cb->Release();
    ctx->OMSetRenderTargets(1,litRT.GetAddressOf(),markerDepth.Get());drawAgain();
    ctx->OMSetDepthStencilState(prevDepth.Get(),stencil);ctx->OMSetBlendState(blend.Get(),factors,sampleMask);
    ctx->OMSetRenderTargets(1,rtv.GetAddressOf(),dsv.Get());++paintDraws;ctx->CopyResource(hist.matrix.Get(),transform.Get());hist.frame=frame;
}
void Render::finish(ID3D11Texture2D* back){
    if(finished||!paintDraws||!projectionQueued||!activeDepth)return;
    finished=true;
    const auto start=Clock::now();
    D3D11_TEXTURE2D_DESC bb{};back->GetDesc(&bb);
    if(bb.Width!=w||bb.Height!=h||bb.SampleDesc.Count!=1)return;
    setupColor(bb.Format);
    ctx->CopyResource(depthCopy.Get(),activeDepth.Get());
    ID3D11ShaderResourceView* sources[]={depthSRV.Get(),paintSRV.Get(),baseSRV.Get(),localSRV.Get(),litSRV.Get(),sunSRV.Get(),markerDepthSRV.Get()};
    ID3D11UnorderedAccessView* gathers[]={gatherUAV.Get(),surfaceUAV.Get(),opaqueUAV.Get(),motionUAV.Get()};
    deferred->CSSetShader(gatherCS.Get(),nullptr,0);deferred->CSSetShaderResources(0,7,sources);
    // Sample locations are expressed in twelfths of an input pixel so that
    // full-rate, 2x2 and 3x3 patterns share an exact mapping in all passes.
    unsigned grid=selectedQuality==bridge::Quality::Native?1:(selectedQuality==bridge::Quality::UltraPerformance?3:2);
    phase.phase[0]=(2*(frame%grid)+1)*(6/grid);
    phase.phase[1]=(2*((frame/grid)%grid)+1)*(6/grid);
    phase.size[0]=w;phase.size[1]=h;
    ctx->UpdateSubresource(phaseCB.Get(),0,nullptr,&phase,0,0);deferred->CSSetConstantBuffers(0,1,phaseCB.GetAddressOf());
    deferred->CSSetUnorderedAccessViews(0,4,gathers,nullptr);
    deferred->Dispatch((lw()+7)/8,(lh()+7)/8,1);execute();ctx->CopyResource(readGather.Get(),gather.Get());
    D3D11_BOX region{0,0,0,verts*16,1,1};
    ctx->CopySubresourceRegion(readStream.Get(),0,0,0,0,stream.Get(),0,&region);
    D3D11_MAPPED_SUBRESOURCE map{};CHECK(ctx->Map(readProjection.Get(),0,D3D11_MAP_READ,0,&map));
    float matrices[44],proj[16];memcpy(matrices,map.pData,sizeof(matrices));memcpy(proj,matrices+16,sizeof(proj));ctx->Unmap(readProjection.Get(),0);
    if(!(proj[0]>0 && proj[5]>0 && proj[11]>0 && std::abs(proj[14]-1)<.001f && std::abs(proj[15])<.001f))return;
    if(restartWorker){stop();restartWorker=false;}if(!ipc.packet)startIPC();
    auto& p=*ipc.packet;auto* payload=(BYTE*)(&p+1);float* vertices=(float*)payload;
    const size_t pixels=size_t(lw())*lh();
    p.frame=frame;p.p00=proj[0];p.p11=proj[5];p.a=proj[10];p.b=proj[11];p.vertices=0;
    p.sampleX=phase.phase[0];p.sampleY=phase.phase[1];
    CHECK(ctx->Map(readLight.Get(),0,D3D11_MAP_READ,0,&map));
    float light[12];memcpy(light,map.pData,sizeof(light));ctx->Unmap(readLight.Get(),0);
    auto direction=[&](const float* e,float* dest){float local[3]{};
        for(int i=0;i<3;i++)for(int j=0;j<3;j++)local[i]+=matrices[32+j*4+i]*e[j];
        float norm=0;for(int i=0;i<3;i++){dest[i]=0;for(int j=0;j<3;j++)dest[i]+=matrices[i*4+j]*local[j];norm+=dest[i]*dest[i];}
        norm=std::sqrt(norm);for(int i=0;i<3;i++)dest[i]/=std::max(norm,.00001f);
    };
    float up[3]={0,0,1};direction(light,p.sunDir);direction(up,p.up);
    memcpy(p.sunRGB,light+4,16);memcpy(p.skyRGB,light+8,16);
    p.directOnly=directOnly;
    CHECK(ctx->Map(readStream.Get(),0,D3D11_MAP_READ,0,&map));
    memcpy(vertices,map.pData,size_t(verts)*16);p.vertices=verts;
    ctx->Unmap(readStream.Get(),0);
    if(!p.vertices)return;
    auto* packed=reinterpret_cast<uint32_t*>(vertices+size_t(p.vertices)*4);
    unsigned masked=0;uint64_t xSum=0,ySum=0;
    CHECK(ctx->Map(readGather.Get(),0,D3D11_MAP_READ,0,&map));
    for(unsigned y=0;y<lh();y++){auto* row=(const uint32_t*)((BYTE*)map.pData+size_t(y)*map.RowPitch);
        memcpy(packed+size_t(y)*lw()*4,row,size_t(lw())*16);
        for(unsigned x=0;x<lw();x++)if(row[x*4+1]){++masked;xSum+=x;ySum+=y;}
    }
    ctx->Unmap(readGather.Get(),0);
    if(!masked)return;
    p.phase=0;SetEvent(ipc.request);HANDLE events[]={ipc.response,ipc.process};
    if(WaitForMultipleObjects(2,events,FALSE,6000)!=WAIT_OBJECT_0||p.status||p.completed!=frame)throw std::runtime_error("DXR worker reply");
    ctx->CopyResource(scene.Get(),back);ctx->UpdateSubresource(hits.Get(),0,nullptr,payload,lw()*16,0);
    for(int i=0;i<3;i++){float axis[3]{};axis[i]=1;direction(axis,phase.basis[i]);}
    phase.lens[0]=p.p00;phase.lens[1]=p.p11;phase.lens[2]=lastRendered?priorPhase.lens[0]:p.p00;phase.lens[3]=lastRendered?priorPhase.lens[1]:p.p11;
    for(int i=0;i<3;i++)for(int j=0;j<3;j++){
        phase.rotation[i][j]=0;
        for(int k=0;k<3;k++)phase.rotation[i][j]+=(lastRendered?priorPhase.basis[k][i]:phase.basis[k][i])*phase.basis[k][j];
        p.view[i*4+j]=phase.basis[i][j];
    }
    p.view[12]=matrices[3];p.view[13]=matrices[7];p.view[14]=matrices[11];p.view[15]=1;
    for(int i=0;i<4;i++)for(int j=0;j<4;j++)p.projection[i*4+j]=proj[j*4+i];
    p.resetHistory=lastRendered+1!=frame||phase.rotation[0][0]+phase.rotation[1][1]+phase.rotation[2][2]<2.2f;
    p.jitter[0]=.5f-phase.phase[0]/12.f;p.jitter[1]=.5f-phase.phase[1]/12.f;
    ctx->UpdateSubresource(phaseCB.Get(),0,nullptr,&phase,0,0);
    ID3D11ShaderResourceView* views[]={sceneSRV.Get(),hitSRV.Get(),surfaceSRV.Get(),opaqueSRV.Get(),guideSRV.Get(),motionSRV.Get()};
    ID3D11UnorderedAccessView* targets[7];for(int i=0;i<7;i++)targets[i]=sharedUAV[i].Get();
    deferred->CSSetShader(prepareCS.Get(),nullptr,0);deferred->CSSetConstantBuffers(0,1,phaseCB.GetAddressOf());
    deferred->CSSetShaderResources(0,6,views);deferred->CSSetUnorderedAccessViews(0,7,targets,nullptr);deferred->Dispatch((lw()+7)/8,(lh()+7)/8,1);execute();
    if(p.mode && !spatialOnly){
    ctx->End(ready.Get());ctx->Flush();HRESULT sync;auto until=Clock::now()+std::chrono::seconds(4);
    while((sync=ctx->GetData(ready.Get(),nullptr,0,0))==S_FALSE){if(Clock::now()>until)throw std::runtime_error("DX11 input timeout");SwitchToThread();}CHECK(sync);
    p.phase=1;SetEvent(ipc.request);
    DWORD wait=WaitForMultipleObjects(2,events,FALSE,goodFrames?5000:60000);if(wait!=WAIT_OBJECT_0||p.status||p.reconstructed!=frame){note("NGX failed mode=%u result=%08x status=%u wait=%u actual=%u frame=%u",p.mode,p.ngxResult,p.status,wait,p.reconstructed,frame);spatialOnly=true;restartWorker=true;}
    if(!spatialOnly&&(!goodFrames||goodFrames%120==0))note("NGX %s Evaluate OK quality=%s result=%08x frame=%u input=%ux%u output=%ux%u",p.mode==1?"Ray Reconstruction":"Super Resolution",qualityOptions[unsigned(selectedQuality)].key,p.ngxResult,p.reconstructed,lw(),lh(),w,h);
    }
    if(!p.mode||spatialOnly){
        setupSpatialColor(bb.Format);
        D3D11_VIEWPORT viewport{0,0,float(w),float(h),0,1};deferred->RSSetViewports(1,&viewport);
        deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);deferred->VSSetShader(tri.Get(),nullptr,0);deferred->PSSetShader(combine.Get(),nullptr,0);
        deferred->PSSetConstantBuffers(0,1,phaseCB.GetAddressOf());
        deferred->PSSetShaderResources(0,5,views);deferred->OMSetRenderTargets(1,outRT.GetAddressOf(),nullptr);deferred->Draw(3,0);execute();
        if(!goodFrames||restartWorker)note("DXR active, spatial reconstruction");
    }
    if(p.mode && !spatialOnly){
        // RR/SR already returns a temporally resolved full-size HDR scene.
        // Reapplying its low-frequency gain to native color restores texture shimmer.
        correctedSRV=ngxOutput;
    }else{
    float orientationChange=0,translationChange=0;
    for(int i=0;i<12;i++)orientationChange=std::max(orientationChange,std::abs(p.view[i]-priorView[i]));
    for(int i=12;i<15;i++)translationChange=std::max(translationChange,std::abs(p.view[i]-priorView[i]));
    const float params[4]={float(w),float(h),lastRendered&&!p.resetHistory?1.f:0.f,orientationChange<.0004f && translationChange<.015f?1.f:0.f};
    memcpy(priorView,p.view,sizeof(priorView));
    ctx->UpdateSubresource(kindBuffer.Get(),0,nullptr,params,0,0);
    D3D11_VIEWPORT viewport{0,0,float(w),float(h),0,1};deferred->RSSetViewports(1,&viewport);
    deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    deferred->VSSetShader(tri.Get(),nullptr,0);deferred->PSSetShader(stabilize.Get(),nullptr,0);
    ID3D11ShaderResourceView* sourcesStable[]={sceneSRV.Get(),(p.mode&&!spatialOnly?ngxOutput:spatialSRV).Get(),historySRV[historyIndex].Get(),guideSRV.Get(),motionSRV.Get(),previousNativeSRV.Get()};
    historyIndex^=1;ID3D11RenderTargetView* outputsStable[]={stableRT.Get(),historyRT[historyIndex].Get()};
    deferred->PSSetShaderResources(0,6,sourcesStable);deferred->PSSetSamplers(0,1,sampler.GetAddressOf());deferred->PSSetConstantBuffers(0,1,kindBuffer.GetAddressOf());
    deferred->OMSetRenderTargets(2,outputsStable,nullptr);deferred->Draw(3,0);execute();ctx->CopyResource(previousNative.Get(),scene.Get());correctedSRV=stableSRV;
    }
    readyForTone=true;lastRendered=frame;priorPhase=phase;
    ++goodFrames;
    const auto now=GetTickCount64();
    bool save=verify && witness<(recordVideo?90u:6u) && now-lastWitness>=(recordVideo?50u:220u) && GetFileAttributesW((captureDir/L"LfsPathLighting.record").c_str())!=INVALID_FILE_ATTRIBUTES;
    savePair=save;if(save){++witness;lastWitness=now;}
    if(save||goodFrames==1||goodFrames%120==0){
        note("live frame=%u result=%u draws=%u triangles=%u paint=%u mask=%u centroid=%.2f,%.2f hits=%u secondary=%u directOnly=%u sun=%.3f sky=%.3f worker_ms=%.2f pass_ms=%.2f dropped=%u witness=%u tick=%llu",
            frame,p.completed,draws,p.vertices/3,paintDraws,masked,double(xSum)/masked,double(ySum)/masked,p.hitCount,p.secondaryHits,p.directOnly,p.sunRGB[0],p.skyRGB[0],p.ms,
            std::chrono::duration<double,std::milli>(Clock::now()-start).count(),dropped,save,GetTickCount64());
    }
}
std::unique_ptr<Render> render;
api::swapchain* currentSwap=nullptr;
thread_local bool busy=false;
struct Guard {Guard(){busy=true;}~Guard(){busy=false;}};
template<class Fn> void safely(Fn&& f){
    if(busy)return;Guard guard;
    try{f();}catch(const std::exception& e){note("Stopped live pass: %s",e.what());if(render){render->failed=true;render->stop();}}
}
void initPipe(api::device* dev,api::pipeline_layout,uint32_t n,const api::pipeline_subobject* parts,api::pipeline pipeline){
    if(dev->get_api()!=api::device_api::d3d11||busy)return;
    safely([&]{
        if(!databaseLoaded){readDatabase();databaseLoaded=true;}
        const auto key=uintptr_t(pipeline.handle);
        for(unsigned i=0;i<n;++i){
            if(parts[i].type!=api::pipeline_subobject_type::pixel_shader)continue;
            const auto& desc=*(const api::shader_desc*)parts[i].data;
            if(!desc.code||!desc.code_size)continue;
            auto match=sceneShaders.find(digest((const BYTE*)desc.code,desc.code_size));
            if(match!=sceneShaders.end())materialTypes[key]=match->second;
        }
    });
}
void destroyPipe(api::device*,api::pipeline p){if(!busy)materialTypes.erase(uintptr_t(p.handle));}
void initSwap(api::swapchain* sc,bool){
    if(sc->get_device()->get_api()!=api::device_api::d3d11)return;
    safely([&]{
        auto* device=(ID3D11Device*)(uintptr_t)sc->get_device()->get_native();
        requestedQuality=savedQuality();
        render=std::make_unique<Render>(device,requestedQuality);currentSwap=sc;
        for(unsigned i=0;i<sc->get_back_buffer_count();i++)render->backs.insert(uintptr_t(sc->get_back_buffer(i).handle));
        auto* tex=(ID3D11Texture2D*)(uintptr_t)sc->get_back_buffer(0).handle;
        D3D11_TEXTURE2D_DESC d{};tex->GetDesc(&d);render->w=d.Width;render->h=d.Height;note("Swapchain %ux%u",d.Width,d.Height);
    });
}
void destroySwap(api::swapchain* sc,bool){if(sc==currentSwap){safely([&]{render.reset();currentSwap=nullptr;});}}
// Generic Depth cannot expose the multisampled scene in this LFS pipeline.
// Share the resolved, reversed-Z depth already used by Ray Reconstruction.
api::effect_runtime* depthRuntime=nullptr;
ComPtr<ID3D11ShaderResourceView> publishedDepth,originalDepth,originalDepthSrgb;
void effectDepth(api::effect_runtime* rt,api::command_list*,api::resource_view,api::resource_view){
    if(!render || !render->backs.count(uintptr_t(rt->get_back_buffer(0).handle)))return;
    auto var=rt->find_texture_variable("HSF.fx","HSFDepth");
    if(!var.handle)return;
    api::resource_view bound{},srgb{};rt->get_texture_binding(var,&bound,&srgb);
    auto* current=reinterpret_cast<ID3D11ShaderResourceView*>(uintptr_t(bound.handle));
    const bool active=render->enabled && !render->failed && render->goodFrames &&
        render->frame-render->lastRendered<=1 && render->samples>1;
    auto* next=active?render->resolvedDepthSRV.Get():nullptr;
    if(next){
        if(!publishedDepth || current!=publishedDepth.Get()){
            originalDepth=current;
            originalDepthSrgb=reinterpret_cast<ID3D11ShaderResourceView*>(uintptr_t(srgb.handle));
        }
        api::resource_view view{uintptr_t(next)};
        if(next!=current)rt->update_texture_bindings("DEPTH",view,view);
        publishedDepth=next;depthRuntime=rt;
    }else if(publishedDepth){
        if(current==publishedDepth.Get())rt->update_texture_bindings("DEPTH",{uintptr_t(originalDepth.Get())},{uintptr_t(originalDepthSrgb.Get())});
        publishedDepth.Reset();originalDepth.Reset();originalDepthSrgb.Reset();depthRuntime=nullptr;
    }
}
void destroyRuntime(api::effect_runtime* rt){
    if(rt==depthRuntime){publishedDepth.Reset();originalDepth.Reset();originalDepthSrgb.Reset();depthRuntime=nullptr;}
}
void destroyDevice(api::device* d){if(d->get_api()==api::device_api::d3d11){safely([&]{materialTypes.clear();});}}
bool drawI(api::command_list* cmd,uint32_t n,uint32_t inst,uint32_t start,int32_t base,uint32_t first){
    if(render && !busy && (uintptr_t)cmd->get_native()==(uintptr_t)render->ctx.Get())safely([&]{render->capture(true,n,inst,start,base,first);});
    return false;
}
bool drawV(api::command_list* cmd,uint32_t n,uint32_t inst,uint32_t start,uint32_t first){
    if(render && !busy && (uintptr_t)cmd->get_native()==(uintptr_t)render->ctx.Get()){
        render->replacedDraw=false;safely([&]{render->capture(false,n,inst,start,0,first);});
        return render->replacedDraw;
    }
    return false;
}
void settings(reshade::api::effect_runtime*){
    if(!render)return;
    if(ImGui::BeginCombo("DLSS quality",qualityOptions[unsigned(requestedQuality)].label)){
        for(unsigned i=0;i<std::size(qualityOptions);i++){
            bool selected=i==unsigned(requestedQuality);
            if(ImGui::Selectable(qualityOptions[i].label,selected)){
                requestedQuality=bridge::Quality(i);
                qualitySaveFailed=!WritePrivateProfileStringA("DLSS","Quality",qualityOptions[i].key,qualityFile().string().c_str());
            }
            if(selected)ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::Text("Render %u x %u   |   Output %u x %u",render->lw(),render->lh(),render->w,render->h);
    if(qualitySaveFailed)ImGui::TextUnformatted("Could not save DLSS quality for the next launch.");
}
void present(api::command_queue*,api::swapchain* sc,const api::rect*,const api::rect*,uint32_t,const api::rect*){
    if(render && sc==currentSwap)safely([&]{
        if(render->verify && render->readyForTone){
            static auto previous=Clock::now();auto now=Clock::now();auto ms=std::chrono::duration<double,std::milli>(now-previous).count();previous=now;
            note("presented frame=%u interval_ms=%.3f tick=%llu",render->frame,ms,GetTickCount64());
        }
        if(render->verify && render->frame%120==0)note("present %u draws=%u paint=%u shaders=%zu recognized=%zu",render->frame,render->draws,render->paintDraws,sceneShaders.size(),materialTypes.size());
        static bool wasDown=false;DWORD foreground=0;GetWindowThreadProcessId(GetForegroundWindow(),&foreground);bool down=foreground==GetCurrentProcessId()&&(GetAsyncKeyState(VK_F8)&0x8000)!=0;
        if(down&&!wasDown){render->enabled=!render->enabled;note("Path lighting %s",render->enabled?"on":"off");}wasDown=down;
        render->resetFrame();
        static ULONGLONG nextRead=0;
        if(GetTickCount64()>=nextRead){
            if(!qualitySaveFailed)requestedQuality=savedQuality();
            nextRead=GetTickCount64()+1000;
        }
        if(requestedQuality!=render->selectedQuality){
            auto device=render->dev;auto backs=std::move(render->backs);
            const UINT width=render->w,height=render->h;const bool enabled=render->enabled;
            render.reset();
            render=std::make_unique<Render>(device.Get(),requestedQuality);
            render->w=width;render->h=height;render->backs=std::move(backs);render->enabled=enabled;
            note("DLSS quality switched to %s",qualityOptions[unsigned(requestedQuality)].key);
        }
    });
}
}
BOOL APIENTRY DllMain(HMODULE mod,DWORD reason,LPVOID){
    if(reason==DLL_PROCESS_ATTACH){
        std::vector<wchar_t> path(32768);GetModuleFileNameW(nullptr,path.data(),DWORD(path.size()));fs::path host(path.data());
        if(_wcsicmp(host.filename().c_str(),L"LFS.exe")!=0)return FALSE;
        game=host.parent_path();GetModuleFileNameW(mod,path.data(),DWORD(path.size()));moduleDir=fs::path(path.data()).parent_path();
        if(!reshade::register_addon(mod))return FALSE;
        wchar_t enabled[8]{};
        if(GetEnvironmentVariableW(L"LFS_PATH_LIGHTING",enabled,8)==1 && enabled[0]==L'0'){
            note("Path lighting inactive.");
            return TRUE;
        }
        using E=reshade::addon_event;
        reshade::register_overlay("LFS Path Lighting",settings);
        reshade::register_event<E::init_pipeline>(initPipe);reshade::register_event<E::destroy_pipeline>(destroyPipe);
        reshade::register_event<E::destroy_device>(destroyDevice);
        reshade::register_event<E::init_swapchain>(initSwap);reshade::register_event<E::destroy_swapchain>(destroySwap);
        reshade::register_event<E::reshade_begin_effects>(effectDepth);reshade::register_event<E::destroy_effect_runtime>(destroyRuntime);
        reshade::register_event<E::draw>(drawV);reshade::register_event<E::draw_indexed>(drawI);reshade::register_event<E::present>(present);
    }else if(reason==DLL_PROCESS_DETACH){reshade::unregister_addon(mod);if(logFile){fclose(logFile);logFile=nullptr;}}
    return TRUE;
}










