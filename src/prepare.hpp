#pragma once
constexpr const char* ngxInputs=R"(
Texture2D<float4> hdr:register(t0),surface:register(t2),original:register(t3);
Texture2D<uint4> rays:register(t1),guides:register(t4);Texture2D<float2> velocity:register(t5);
RWTexture2D<float4> color:register(u0),diffuse:register(u3),specular:register(u4),normals:register(u5);
RWTexture2D<float> depth:register(u1),distance:register(u6); RWTexture2D<float2> motion:register(u2);
cbuffer Phase:register(b0){uint2 phase,fullSize;float4 basis[3];float4 farReproject[3];float4 lens;}
[numthreads(8,8,1)]void depthOnly(uint2 p:SV_DispatchThreadID){
 uint w,h;depth.GetDimensions(w,h);
 if(p.x<w && p.y<h)depth[p]=asfloat(guides[p].x);
}
[numthreads(8,8,1)]void main(uint2 p:SV_DispatchThreadID){
 uint w,h;color.GetDimensions(w,h);if(p.x>=w||p.y>=h)return;
 uint2 samplePos=nativePixel(p,fullSize,uint2(w,h),phase);float4 native=hdr.Load(int3(samplePos,0));
 float2 ndc=(samplePos+.5)/fullSize*float2(2,-2)+float2(-1,1);
 uint4 guide=guides[p];float4 albedo=surface[p],old=original[p],r=asfloat(rays[p]);uint packed=asuint(r.a);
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
 float3 replacement=0;
 if(guide.y)replacement=filteredLighting(guides,rays,p,uint2(w,h),fullSize,phase,guide,albedo.rgb,float3(.19,80,24));
 float change=length(native.rgb-old.rgb)/(.06+length(old.rgb));
 float support=guide.y?old.a*(1-smoothstep(.03,.30,change))*saturate(albedo.a):0;
 color[p]=float4(max(0,native.rgb+support*(replacement-old.rgb)),1);
}
)";

