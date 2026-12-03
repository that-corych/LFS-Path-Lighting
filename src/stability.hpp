#pragma once
constexpr const char* stabilitySource=R"(
Texture2D<float4> nativeColor:register(t0),reconstructed:register(t1),history:register(t2);
Texture2D<uint4> guide:register(t3);Texture2D<float2> velocity:register(t4);
Texture2D<float4> priorNative:register(t5);
SamplerState bilinear:register(s0);
cbuffer Stabilize:register(b0){float2 size;float historyValid;float stillCamera;}
struct Result{float4 color:SV_Target0;float4 correction:SV_Target1;};
Result main(float4 position:SV_Position){
 uint w,h;guide.GetDimensions(w,h);uint2 dims=uint2(w,h);
 int2 p=int2(position.xy),low=((2*uint2(p)+1)*dims)/(2*uint2(size));uint4 g=guide.Load(int3(low,0));
 float4 base=nativeColor.Load(int3(p,0));float z=asfloat(g.x);Result o;
  float3 prior=priorNative.Load(int3(p,0)).rgb;
 float unchanged=1-smoothstep(.008,.045,length(prior-base.rgb)/(.09+length(base.rgb)));
 if(g.y==0){float4 old=history.Load(int3(p,0));float keep=historyValid*stillCamera*unchanged;
   float3 carried=old.rgb*keep*.96;
   o.color=float4(max(0,(base.rgb+.035)*exp2(carried)-.035),base.a);o.correction=float4(carried,old.a*keep);return o;}
 // Preserve high-frequency LFS textures. Reconstruct the change in incident
 // illumination and suppress samples from the opposite side of a silhouette.
 float3 nativeMean=0,reconMean=0;float sum=0;
 [unroll]for(int j=-1;j<=1;j++)[unroll]for(int i=-1;i<=1;i++){
   int2 q=clamp(p+int2(i,j)*2,0,int2(size)-1);uint4 neighbor=guide.Load(int3(((2*uint2(q)+1)*dims)/(2*uint2(size)),0));
   if(!neighbor.y)continue;
   float weight=exp(-100*abs(asfloat(neighbor.x)-z)/max(.0001,z))*(i==0?2:1)*(j==0?2:1);
   nativeMean+=weight*nativeColor.Load(int3(q,0)).rgb;reconMean+=weight*reconstructed.Load(int3(q,0)).rgb;sum+=weight;
 }
 float3 current=clamp(log2((reconMean+.035*sum)/(nativeMean+.035*sum)),-1.8,1.8);
 float2 mv=velocity.Load(int3(low,0))*float2(.5,-.5),uv=position.xy/size+mv;
 if(historyValid && all(uv>0) && all(uv<1)){
   float4 old=history.SampleLevel(bilinear,uv,0);
   float trust=depthAgreement(old.a,z);
   trust*=lerp(.90,.55,saturate(length(mv*size)/10));
   float stationary=stillCamera*unchanged*(1-saturate(length(mv*size)*2));
   float4 same=history.Load(int3(p,0));
   // Apply each depth test to the correction from that same location.
   float3 reprojected=lerp(current,old.rgb,trust);
   float3 fixedPixel=lerp(current,same.rgb,.993*depthAgreement(same.a,z));
   current=lerp(reprojected,fixedPixel,stationary);
 }
 o.correction=float4(current,z);o.color=float4(max(0,(base.rgb+.035)*exp2(current)-.035),base.a);return o;
}
)";

