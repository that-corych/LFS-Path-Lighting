#pragma once
constexpr const char* ngxInputs=R"(
Texture2D<float4> hdr:register(t0),rays:register(t1),surface:register(t2),original:register(t3);
Texture2D<uint4> guides:register(t4);Texture2D<float2> velocity:register(t5);
RWTexture2D<float4> color:register(u0),diffuse:register(u3),specular:register(u4),normals:register(u5);
RWTexture2D<float> depth:register(u1),distance:register(u6); RWTexture2D<float2> motion:register(u2);
cbuffer Phase:register(b0){uint2 phase,fullSize;float4 basis[3];float4 farReproject[3];float4 lens;}
float3 decode(uint v){return float3(v&255,(v>>8)&255,(v>>16)&255)/255.;}
// Hardware depth is affine across a projected triangle. Near the horizon
// even adjacent asphalt pixels can have very different depths. Estimate its
// slope independently on each axis, avoiding steps across silhouettes.
float depthSlope(int2 p,int2 axis,int2 limit,uint4 center){
 uint4 lo=guides[clamp(p-axis,0,limit)],hi=guides[clamp(p+axis,0,limit)];
 float z=asfloat(center.x),back=z-asfloat(lo.x),ahead=asfloat(hi.x)-z;
 bool useLo=lo.y==center.y && all(p-axis>=0);
 bool useHi=hi.y==center.y && all(p+axis<=limit);
 if(useLo && useHi)return abs(back)<abs(ahead)?back:ahead;
 return useLo?back:(useHi?ahead:0);
}
[numthreads(8,8,1)]void main(uint2 p:SV_DispatchThreadID){
 uint w,h;color.GetDimensions(w,h);if(p.x>=w||p.y>=h)return;
 uint2 samplePos=min(((12*p+phase)*fullSize)/(12*uint2(w,h)),fullSize-1);float4 native=hdr.Load(int3(samplePos,0));
 float2 ndc=(samplePos+.5)/fullSize*float2(2,-2)+float2(-1,1);
 uint4 guide=guides[p];float4 albedo=surface[p],old=original[p],r=rays[p];uint packed=asuint(r.a);
 float2 delta=velocity[p];float3 viewDir=float3(ndc/lens.xy,1);
 if(!guide.y){
   float3 pd=float3(dot(viewDir,farReproject[0].xyz),dot(viewDir,farReproject[1].xyz),dot(viewDir,farReproject[2].xyz));
   delta=pd.z>.0001?pd.xy*lens.zw/pd.z-ndc:0;
 }
 depth[p]=asfloat(guide.x);motion[p]=delta*float2(.5*w,-.5*h);
 float2 xy=float2((guide.y-1)&2047,(guide.y-1)>>11)/2047*2-1;
 float3 n=float3(xy,1-abs(xy.x)-abs(xy.y));if(n.z<0)n.xy=(1-abs(n.yx))*float2(n.x<0?-1:1,n.y<0?-1:1);n=normalize(n);
 float gloss=(guide.z>>24)/255.;float3 worldNormal=float3(dot(n,basis[0].xyz),dot(n,basis[1].xyz),dot(n,basis[2].xyz));
 normals[p]=float4(guide.y?worldNormal:float3(0,0,1),1-gloss);
 diffuse[p]=float4(guide.y?albedo.rgb:native.rgb,1);specular[p]=float4(gloss*.04,gloss*.04,gloss*.04,1);
 distance[p]=exp2((packed>>25)*(11./127))-1;
  // Filter irradiance before remodulating it by the LFS texture. A sparse
 // sample hitting the sky inside the cockpit otherwise remains a bright dot.
 float3 lightSum=0,specSum=0;float sum=0;
 if(guide.y){
   int2 limit=int2(w,h)-1;
   float2 slope=float2(depthSlope(p,int2(1,0),limit,guide),depthSlope(p,int2(0,1),limit,guide));
   float z=asfloat(guide.x);
   [unroll]for(int j=-2;j<=2;j++)[unroll]for(int i=-2;i<=2;i++){
      int2 q=clamp(int2(p)+int2(i,j),0,int2(w,h)-1);uint4 gg=guides[q];
      if(!gg.y||((gg.z^guide.z)&0xff000000))continue;
      float2 other=float2((gg.y-1)&2047,(gg.y-1)>>11)/2047*2-1;
      float predicted=z+dot(slope,float2(q-int2(p)));
      float weight=exp(-.19*(i*i+j*j)-80*abs(asfloat(gg.x)-predicted)/max(.0001,z)-12*length(xy-other));
      float4 tap=rays[q];lightSum+=weight*max(0,tap.rgb);specSum+=weight*(exp2(decode(asuint(tap.a))*5)-1);sum+=weight;
   }
 }
 float3 replacement=(albedo.rgb*lightSum+specSum)/max(sum,.0001);
 float change=length(native.rgb-old.rgb)/(.06+length(old.rgb));
 float support=guide.y?old.a*(1-smoothstep(.03,.30,change))*saturate(albedo.a):0;
 color[p]=float4(max(0,native.rgb+support*(replacement-old.rgb)),1);
}
)";

