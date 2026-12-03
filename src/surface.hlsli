// The depth stored by the pixel-frequency marker is evaluated at the native
// pixel center. Its hardware coverage depth can differ at each MSAA sample.
uint2 nativePixel(uint2 cell, uint2 fullSize, uint2 renderSize, uint2 phase)
{
    return min(((12 * cell + phase) * fullSize) / (12 * renderSize), fullSize - 1);
}

float3 primaryPosition(uint2 cell, uint2 fullSize, uint2 renderSize, uint2 phase,
                       float depth, float4 projection)
{
    uint2 pixel = nativePixel(cell, fullSize, renderSize, phase);
    float2 ndc = (pixel + 0.5) / float2(fullSize) * float2(2,-2) + float2(-1,1);
    float z = projection.y / (depth - projection.x);
    return z * float3(ndc / projection.zw, 1);
}

float3 cameraSideNormal(float3 n, float3 viewPos, float3 dx, float3 dy)
{
    // A shading normal can point past the eye on nearly tangent asphalt.
    // Choose the camera-facing side of the triangle before biasing the ray.
    float3 face = cross(dx, dy);
    float facing = dot(face, viewPos);
    if (facing == 0) return dot(n, viewPos) > 0 ? -n : n;
    if (facing > 0) face = -face;
    return dot(n, face) < 0 ? -n : n;
}

float depthTolerance(float depth)
{
    return 5.0 / 16777215.0 + depth * 0.0001;
}

bool visibleMarker(float2 marker, float sceneDepth, float capturedDepth)
{
    return marker.y >= 1 && marker.x > 0 && sceneDepth > 0 &&
           abs(sceneDepth - capturedDepth) <= depthTolerance(sceneDepth);
}

bool preferMarker(float2 candidate, float2 anchor)
{
    // LFS uses reversed Z. Break equal center-depth ties by the packed
    // normal so permuting MSAA samples cannot change the chosen surface.
    return candidate.x > anchor.x || (candidate.x == anchor.x && candidate.y > anchor.y);
}

int2 octCode(uint packed)
{
    uint v = packed - 1;
    return int2(v & 2047, v >> 11);
}

bool compatibleNormals(uint a, uint b)
{
    // Adjacent triangles on a smooth surface can round to adjacent codes.
    return a != 0 && b != 0 && all(abs(octCode(a) - octCode(b)) <= 1);
}

bool sameSurface(float2 marker, float2 anchor)
{
    return abs(anchor.x - marker.x) <= depthTolerance(anchor.x) && compatibleNormals(uint(marker.y), uint(anchor.y));
}

float axisSlope(float back, float ahead, int backPixels, int aheadPixels,
                bool useLo, bool useHi)
{
    back /= max(1, backPixels);
    ahead /= max(1, aheadPixels);
    if (useLo && useHi) return abs(back) < abs(ahead) ? back : ahead;
    return useLo ? back : (useHi ? ahead : 0);
}

float depthAgreement(float historyDepth, float currentDepth)
{
    return historyDepth > 0 ? exp(-60 * abs(historyDepth - currentDepth) / max(0.0001, currentDepth)) : 0;
}

// Depth is affine in native raster coordinates on a projected triangle.
// Fractional quality scales and odd dimensions give unequal tap spacing.
float3 filteredLighting(Texture2D<uint4> guides, Texture2D<uint4> rays,
                        int2 p, uint2 dims, uint2 fullSize, uint2 phase,
                        uint4 center, float3 albedo, float3 falloff)
{
    int2 limit = int2(dims) - 1;
    int2 origin = nativePixel(p, fullSize, dims, phase);
    int2 offsets[5];
    [unroll] for (int k = -2; k <= 2; ++k) {
        uint2 cell = clamp(p + k, 0, limit);
        offsets[k+2] = int2(nativePixel(cell, fullSize, dims, phase)) - origin;
    }

    float z = asfloat(center.x);
    float2 slope;
    [unroll] for (int axis = 0; axis < 2; ++axis) {
        int2 step = axis == 0 ? int2(1,0) : int2(0,1);
        uint4 lo = guides[clamp(p-step, 0, limit)], hi = guides[clamp(p+step, 0, limit)];
        slope[axis] = axisSlope(z - asfloat(lo.x), asfloat(hi.x) - z,
            -offsets[1][axis], offsets[3][axis],
            offsets[1][axis] < 0 && compatibleNormals(lo.y, center.y) && (lo.z >> 24) == (center.z >> 24),
            offsets[3][axis] > 0 && compatibleNormals(hi.y, center.y) && (hi.z >> 24) == (center.z >> 24));
    }

    float3 diffuse = 0, specular = 0;
    float sum = 0;
    [unroll] for (int j = -2; j <= 2; ++j) [unroll] for (int i = -2; i <= 2; ++i) {
        int2 q = clamp(p + int2(i,j), 0, limit);
        uint4 tap = guides[q];
        if (!tap.y || (tap.z >> 24) != (center.z >> 24)) continue;
        float predicted = z + dot(slope, float2(offsets[i+2].x, offsets[j+2].y));
        float residual = abs(asfloat(tap.x) - predicted) / max(0.0001, z);
        float weight = exp(-dot(falloff, float3(i*i+j*j, residual,
            length(float2(octCode(center.y) - octCode(tap.y)) / 2047))));
        float4 ray = asfloat(rays[q]);
        uint packed = asuint(ray.a);
        float3 rgb = float3(packed & 255, (packed >> 8) & 255, (packed >> 16) & 255) / 255;
        diffuse += weight * max(0, ray.rgb);
        specular += weight * (exp2(rgb * 5) - 1);
        sum += weight;
    }
    return (albedo * diffuse + specular) / max(0.0001, sum);
}
