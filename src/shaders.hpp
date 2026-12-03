#pragma once
constexpr const char* geometrySource=R"(
Texture2D<float4> diffuse:register(t0);SamplerState ss:register(s0);
cbuffer Material:register(b0){float4 kind;}
cbuffer TransformGS:register(b1){float4 tx[12];}
struct V {float4 p:SV_Position;float4 c:COLOR0;float3 uv:TEXCOORD0;};
struct G {float4 p:SV_Position;uint rgb:COLOR0;};
[maxvertexcount(3)]void main(triangle V v[3],inout TriangleStream<G> stream){
 float2 uv=(v[0].uv.xy+v[1].uv.xy+v[2].uv.xy)/3;
 float4 tex=diffuse.SampleLevel(ss,uv,3);float3 base=tex.rgb*(v[0].c.rgb+v[1].c.rgb+v[2].c.rgb)/3;
 uint3 c=round(sqrt(saturate(base))*255);uint packed=c.r|(c.g<<8)|(c.b<<16)|((kind.x>.5 && tex.a<.45?0u:255u)<<24);
  bool valid=(packed>>24)!=0 && abs(tx[7].z-1)<.001 && abs(tx[7].w)<.001 && tx[4].x>0 && tx[5].y>0;
 [unroll]for(int j=0;j<3;j++){float4 q=v[j].p;valid=valid && all(abs(q)<100000) && abs(q.z-(tx[6].z*q.w+tx[6].w))<.0005;}
 [unroll]for(int i=0;i<3;i++){G g;g.p=valid?float4(v[i].p.xy/float2(tx[4].x,tx[5].y),v[i].p.w,1):float4(0,0,0,1);g.rgb=packed;stream.Append(g);}
}
)";
constexpr const char* maskSource=R"(
cbuffer Daylight:register(b1){float4 sunDir,sunRGB,skyRGB;}
cbuffer Transform:register(b10){float4 m[12];}
cbuffer Prior:register(b13){float4 previous[12];}
cbuffer Harmonics:register(b11){float4 sh[16];}
cbuffer Material:register(b12){float4 kind;}
Texture2D<float4> diffuse:register(t0);SamplerState ss:register(s0);
struct Surface{float2 marker:SV_Target0;float4 base:SV_Target1;float4 local:SV_Target2;float4 reference:SV_Target3;};
float term(float4 n,int i){return dot(n,n.x*sh[i]+n.y*sh[i+1]+n.z*sh[i+2]+sh[i+3]);}
Surface main(float4 pos:SV_Position,float4 c:COLOR0,float3 uv:TEXCOORD0,float4 light:TEXCOORD4,float3 n:TEXCOORD2,float3 viewPos:TEXCOORD1){
 float4 tex=diffuse.Sample(ss,uv.xy);if(kind.x>.5)clip(tex.a-.45);
 float3 localNormal=n.x*m[8].xyz+n.y*m[9].xyz+n.z*m[10].xyz;
 float3 vn=normalize(float3(dot(localNormal,m[0].xyz),dot(localNormal,m[1].xyz),dot(localNormal,m[2].xyz)));
 float2 oct=vn.xy/max(.0001,dot(abs(vn),1));if(vn.z<0)oct=(1-abs(oct.yx))*float2(oct.x>=0?1:-1,oct.y>=0?1:-1);
 uint2 b=round(saturate(oct*.5+.5)*2047);Surface s;s.marker=float2(pos.z,1+b.x+2048*b.y);
 s.base=float4(max(0,tex.rgb*c.rgb),min(1,exp(uv.z)));
 // Native per-vertex irradiance contains sky SH and vertex/local lighting.
 float4 N=float4(n,1);float3 env=float3(term(N,0),term(N,4),term(N,8));
 float3 sunlight=max(0,dot(normalize(n),sunDir.xyz))*sunRGB.rgb;
 float transmission=s.base.a;float3 pedestal=lerp(skyRGB.rgb,s.base.rgb*light.rgb,transmission);
 float3 luma=float3(.2126,.7152,.0722);s.reference=float4(dot(pedestal,luma),dot(sunlight*s.base.rgb*transmission,luma),0,0);
 float3 v=viewPos-float3(m[0].w,m[1].w,m[2].w);float4 loc=float4(v.x*m[0].xyz/max(dot(m[0].xyz,m[0].xyz),1e-10)+v.y*m[1].xyz/max(dot(m[1].xyz,m[1].xyz),1e-10)+v.z*m[2].xyz/max(dot(m[2].xyz,m[2].xyz),1e-10),1);
 float4 pv=float4(dot(previous[0],loc),dot(previous[1],loc),dot(previous[2],loc),1);float4 pc=float4(dot(previous[4],pv),dot(previous[5],pv),dot(previous[6],pv),dot(previous[7],pv));
 s.reference.zw=pc.w>.01?clamp(pc.xy/pc.w-viewPos.xy*float2(m[4].x,m[5].y)/max(.01,viewPos.z),-2,2):0;
 s.local=float4(max(0,light.rgb-max(0,env)*saturate(light.w)),kind.y);return s;
}
)";
constexpr const char* gatherSource=R"(
#ifdef MULTI
Texture2DMS<float> depthTex:register(t0);Texture2DMS<float2> marker:register(t1);
Texture2DMS<float> markerDepth:register(t6);
Texture2DMS<float4> albedo:register(t2),local:register(t3),original:register(t4),reference:register(t5);
#define SAMPLE(tex,p,i) tex.Load(p,i)
#else
Texture2D<float> depthTex:register(t0);Texture2D<float2> marker:register(t1);
Texture2D<float> markerDepth:register(t6);
Texture2D<float4> albedo:register(t2),local:register(t3),original:register(t4),reference:register(t5);
#define SAMPLE(tex,p,i) tex.Load(int3(p,0))
#endif
cbuffer PixelPhase:register(b0){uint2 phase;uint2 fullSize;}
RWTexture2D<float2> velocity:register(u3);
RWTexture2D<uint4> outputTex:register(u0);RWTexture2D<float4> surface:register(u1);
RWTexture2D<float4> opaque:register(u2);
uint pack(float3 c){uint3 b=round(saturate(c)*255);return b.x|(b.y<<8)|(b.z<<16);}
[numthreads(8,8,1)]void main(uint2 dst:SV_DispatchThreadID){
 uint w,h;outputTex.GetDimensions(w,h);if(any(dst>=uint2(w,h)))return;
 uint2 p=min(((12*dst+phase)*fullSize)/(12*uint2(w,h)),fullSize-1);
 uint ns=1;
#ifdef MULTI
 depthTex.GetDimensions(w,h,ns);
#endif
 uint count=0;float4 base=0,native=0,lights=0;float visibility=0;float2 anchor=0,motion=0;
 [loop]for(uint i=0;i<ns;i++){
   float z=SAMPLE(depthTex,p,i);float2 m=SAMPLE(marker,p,i);
   // Compare hardware depths at the same MSAA sample. The interpolated
   // pixel-center depth in m.x is for placing the ray, not testing coverage.
   if(m.y<1||m.x<=0||z<=0||abs(z-SAMPLE(markerDepth,p,i))>5./16777215.+z*.0001)continue;
   if(count==0)anchor=m;else if(abs(anchor.x-m.x)>max(.000001,m.x*.005))continue;
   float4 ref=SAMPLE(reference,p,i),lit=SAMPLE(original,p,i);
   visibility+=ref.y>.012?saturate((dot(lit.rgb,float3(.2126,.7152,.0722))-ref.x)/ref.y):1;
   base+=SAMPLE(albedo,p,i);native+=lit;lights+=SAMPLE(local,p,i);motion+=ref.zw;count++;
 }
 if(!count){outputTex[dst]=uint4(asuint(SAMPLE(depthTex,p,0)),0,0,0);surface[dst]=0;opaque[dst]=0;velocity[dst]=0;return;}
 base/=count;lights/=count;native/=count;
 outputTex[dst]=uint4(asuint(anchor.x),uint(anchor.y),pack(sqrt(saturate(base.rgb)))|(uint(round(lights.a*255))<<24),pack(log2(1+max(0,lights.rgb))*.2)|(uint(round(255*visibility/count))<<24));
 velocity[dst]=motion/count;surface[dst]=base;opaque[dst]=float4(native.rgb,count/(float)ns);
}
)";
constexpr const char* compositeSource=R"(
Texture2D<float4> scene:register(t0),rays:register(t1),surface:register(t2),opaque:register(t3);
Texture2D<uint4> guides:register(t4);
float4 vs(uint id:SV_VertexID):SV_Position{return float4(id==2?3:-1,id==1?3:-1,0,1);}
float3 unpack(uint v){return float3(v&255,(v>>8)&255,(v>>16)&255)/255.;}
float4 ps(float4 pos:SV_Position):SV_Target{
 uint w,h,fw,fh;guides.GetDimensions(w,h);scene.GetDimensions(fw,fh);
 int2 full=int2(pos.xy),p=((2*uint2(full)+1)*uint2(w,h))/(2*uint2(fw,fh));float4 hdr=scene.Load(int3(full,0)),old=opaque.Load(int3(p,0)),albedo=surface.Load(int3(p,0));
 uint4 guide=guides.Load(int3(p,0));if(!guide.y||old.a==0)return hdr;
 float3 diffuse=0,spec=0;float total=0;
 float2 n=float2((guide.y-1)&2047,(guide.y-1)>>11)/2047;float z=asfloat(guide.x);
 [unroll]for(int y=-2;y<=2;y++)[unroll]for(int x=-2;x<=2;x++){
   int2 q=clamp(p+int2(x,y),int2(0,0),int2(w-1,h-1));uint4 g=guides.Load(int3(q,0));
   if(!g.y||((g.z^guide.z)&0xff000000))continue;
   float2 nq=float2((g.y-1)&2047,(g.y-1)>>11)/2047;
   float weight=exp(-.17*(x*x+y*y)-150*abs(asfloat(g.x)-z)/max(z,.0001)-22*length(n-nq));
   float4 r=rays.Load(int3(q,0));diffuse+=r.rgb*weight;spec+=(exp2(unpack(asuint(r.a))*5)-1)*weight;total+=weight;
 }
 float3 fresh=(albedo.rgb*diffuse+spec)/max(.0001,total);
 // A later native transparent draw changes the HDR pixel after the opaque
 // reference. Protect that pixel's native compositing at glass and smoke edges.
 float change=length(hdr.rgb-old.rgb)/(.06+length(old.rgb));
 float support=old.a*(1-smoothstep(.03,.30,change))*saturate(albedo.a);
 return float4(max(0,hdr.rgb+support*(fresh-old.rgb)),hdr.a);
}
)";




