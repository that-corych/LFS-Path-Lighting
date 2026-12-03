struct Fixture {
    uint2 cell, fullSize, renderSize, phase;
    float depth, padding;
};
StructuredBuffer<Fixture> cases : register(t0);
RWStructuredBuffer<float4> origins : register(u0);

[numthreads(1,1,1)]
void main(uint id : SV_DispatchThreadID)
{
    Fixture f = cases[id];
    float3 p = primaryPosition(f.cell, f.fullSize, f.renderSize, f.phase, f.depth, float4(0,0.1,1.5,2));
    // The camera is above the road. Tilt the shading normal two degrees
    // and exercise both windings and both input normal orientations.
    float3 n = normalize(float3(0,1,0.035));
    if (id & 1) n = -n;
    float3 dy = float3(0,0,(id & 2) ? -1 : 1);
    origins[id] = float4(p, cameraSideNormal(n, p, float3(1,0,0), dy).y);
}
