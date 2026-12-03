#include "surface.hlsli"
RaytracingAccelerationStructure scene:register(t0);
ByteAddressBuffer vertices:register(t1);Texture2D<uint4> surfaces:register(t2);
RWTexture2D<uint4> output:register(u0);
RWByteAddressBuffer tileStats:register(u1);
cbuffer Lighting:register(b0){
 uint W,H,frame,directOnly;float A,B,Px,Py;
 float4 sunDir,sunRGB,skyRGB,up;
 uint2 fullSize,sampleOffset;uint collectStats;
};
float rand(inout uint s){s=s*747796405u+2891336453u;uint v=((s>>((s>>28)+4))^s)*277803737u;return ((v^(v>>22))>>8)/16777216.;}
float3 around(float3 n,float3 v){
 float3 t=normalize(cross(abs(n.z)<.95?float3(0,0,1):float3(0,1,0),n));return normalize(t*v.x+cross(n,t)*v.y+n*v.z);
}
float3 cosine(float3 n,inout uint s){float r=sqrt(rand(s)),p=6.2831853*rand(s);return around(n,float3(r*cos(p),r*sin(p),sqrt(1-r*r)));}
float3 rgb(uint v){return float3(v&255,(v>>8)&255,(v>>16)&255)/255.;}
float3 localLight(uint v){return exp2(rgb(v)*5)-1;}
float3 sky(float3 dir){return max(0,skyRGB.rgb)*lerp(.30,1.3,saturate(.5+.5*dot(dir,up.xyz)));}
float3 normal(uint packed){
 uint v=packed-1;float2 xy=float2(v&2047,v>>11)/2047*2-1;
 float3 n=float3(xy,1-abs(xy.x)-abs(xy.y));if(n.z<0)n.xy=(1-abs(n.yx))*float2(n.x<0?-1:1,n.y<0?-1:1);return normalize(n);
}
bool trace(float3 origin,float3 direction,out float distance,out uint tri){
 RayDesc ray;ray.Origin=origin;ray.Direction=direction;ray.TMin=.008;ray.TMax=1800;
 RayQuery<RAY_FLAG_FORCE_OPAQUE> q;q.TraceRayInline(scene,RAY_FLAG_NONE,255,ray);while(q.Proceed()){}
 if(q.CommittedStatus()==COMMITTED_TRIANGLE_HIT){distance=q.CommittedRayT();tri=q.CommittedPrimitiveIndex();return true;}
 distance=1800;tri=0;return false;
}
float3 lightAt(float3 p,float3 n,inout uint s){
 float phi=6.2831853*rand(s),r=.00465*sqrt(rand(s));float3 l=around(sunDir.xyz,float3(r*cos(phi),r*sin(phi),1));
 float nl=saturate(dot(n,l));if(nl<.001||max(sunRGB.r,max(sunRGB.g,sunRGB.b))<.0005)return 0;
 RayDesc ray;ray.Origin=p+n*max(.015,length(p)*.00005);ray.Direction=l;ray.TMin=.005;ray.TMax=1800;
 RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH|RAY_FLAG_FORCE_OPAQUE> q;
 q.TraceRayInline(scene,RAY_FLAG_NONE,255,ray);while(q.Proceed()){}
 return q.CommittedStatus()==COMMITTED_TRIANGLE_HIT?0:sunRGB.rgb*nl;
}
float3 secondary(float3 p,float3 dir,inout uint rng,inout uint anyHit,out float hitDistance){
 hitDistance=1800;
 float3 result=0,throughput=1;
 [loop]for(uint bounce=0;bounce<2;bounce++){
   uint id;float dist;
   if(!trace(p,dir,dist,id)){result+=throughput*sky(dir);break;}
   if(!bounce)hitDistance=dist;anyHit=1;p+=dir*dist;
   uint address=id*48;float3 a=asfloat(vertices.Load3(address)),b=asfloat(vertices.Load3(address+16)),c=asfloat(vertices.Load3(address+32));
   float3 n=normalize(cross(b-a,c-a));if(dot(n,dir)>0)n=-n;
   float3 diffuse=rgb(vertices.Load(address+12));diffuse*=diffuse;
   float3 local=0;float nativeVisibility=1;
   if(p.z>.1){
     float2 uv=.5+.5*p.xy*float2(Px,-Py)/p.z;
     if(all(uv>=0)&&all(uv<1)){
        uint2 xy=min(uint2(uv*float2(W,H)),uint2(W,H)-1);uint4 g=surfaces[xy];
        if(g.y && abs(B/(asfloat(g.x)-A)-p.z)<max(.055,p.z*.005)){float3 sampled=rgb(g.z);diffuse=sampled*sampled;local=localLight(g.w);nativeVisibility=(g.w>>24)/255.;}
     }
   }
   result+=throughput*diffuse*(local+nativeVisibility*lightAt(p,n,rng));throughput*=diffuse;
   dir=cosine(n,rng);p+=n*max(.016,length(p)*.00006);
 }
 return result;
}
uint2 shade(uint2 xy){
 if(xy.x>=W||xy.y>=H)return 0;
 uint4 g=surfaces[xy];if(!g.y){output[xy]=0;return 0;}
 // Depth belongs to the selected native pixel, including at a clamped odd edge.
 // Using the half-resolution cell center places rays below grazing surfaces.
 float3 p=primaryPosition(xy,fullSize,uint2(W,H),sampleOffset,asfloat(g.x),float4(A,B,Px,Py));
 float3 n=normal(g.y),eye=normalize(-p);
 uint rng=(xy.y*W+xy.x+1)*2654435761u+frame*2246822519u;
 float3 illumination=localLight(g.w)+((g.w>>24)/255.)*lightAt(p,n,rng),spec=0;
 uint hit=0;float specDistance=1800;float3 origin=p+n*max(.018,length(p)*.00008);
 if(!directOnly){
    // Integrate the linear sky analytically. Trace the difference from an
    // unobstructed sky so that open asphalt does not sparkle between samples.
    float3 indirect=max(0,skyRGB.rgb)*(.8+dot(n,up.xyz)/3);
    float rotation=frac((xy.x+.5)*.754877666+(xy.y+.5)*.569840296+float(frame%256)*.61803399);
    float radial=frac((xy.x+.5)*.569840296+(xy.y+.5)*.754877666+float(frame%256)*.41421356);
    [loop]for(uint i=0;i<2;i++){float r=sqrt((i+radial)/2),az=6.2831853*frac(rotation+i*.5);
       float3 direction=around(n,float3(r*cos(az),r*sin(az),sqrt(1-r*r)));float diffuseDistance;
       indirect+=(secondary(origin,direction,rng,hit,diffuseDistance)-sky(direction))*.5;}
    illumination+=max(0,indirect);
    float gloss=(g.z>>24)/255.;
    if(gloss>.12){
       float3 direction=normalize(lerp(reflect(-eye,n),cosine(n,rng),.04+.22*(1-gloss)));
       float f=.035+.965*pow(1-saturate(dot(eye,n)),5);
       spec=secondary(origin,direction,rng,hit,specDistance)*f*gloss;
    }
 }
 uint3 enc=round(255*saturate(log2(1+max(0,spec))/5));
 uint packed=enc.x|(enc.y<<8)|(enc.z<<16)|(hit<<24)|(uint(round(127*saturate(log2(1+specDistance)/11)))<<25);
 output[xy]=uint4(asuint(min(illumination,32)),packed);
 return uint2(illumination.x>0,hit);
}
groupshared uint2 counts[64];
[numthreads(8,8,1)]void main(uint2 xy:SV_DispatchThreadID,uint2 tile:SV_GroupID,uint lane:SV_GroupIndex){
 uint2 hits=shade(xy);
 if(collectStats){
   counts[lane]=hits;
   GroupMemoryBarrierWithGroupSync();
   if(lane==0){
     uint2 total=0;
     [unroll]for(uint i=0;i<64;i++)total+=counts[i];
     tileStats.Store2(8*(tile.y*((W+7)/8)+tile.x),total);
   }
 }
}




