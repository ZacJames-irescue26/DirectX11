// DDGI step 2: one thread group per probe blends this frame's rays into the probe's
// irradiance (8x8) and distance (16x16) octahedral tiles, with hysteresis, and fills
// each tile's 1-texel border so bilinear filtering wraps correctly.
// Reads last frame's atlases (t3/t4) and writes the new ones (u0/u1): ping-pong, because
// D3D11 can't read RGBA16F/RG16F from a UAV.

#define DDGI_CB_REGISTER b1
#define DDGI_IRRADIANCE_REGISTER t3
#define DDGI_DISTANCE_REGISTER t4
#define DDGI_SAMPLER_REGISTER s0
#include "../include/DDGICommon.hlsli"

StructuredBuffer<float4> RayData : register(t0);

RWTexture2D<float4> IrradianceOut : register(u0);
RWTexture2D<float2> DistanceOut   : register(u1);

#define MAX_RAYS 256

groupshared float3 gsRayRadiance[MAX_RAYS];
groupshared float  gsRayDistance[MAX_RAYS];
groupshared float3 gsRayDir[MAX_RAYS];
groupshared float3 gsIrr[DDGI_IRR_TEXELS * DDGI_IRR_TEXELS];
groupshared float2 gsDist[DDGI_DIST_TEXELS * DDGI_DIST_TEXELS];

// Octahedral border: which interior texel (1..S) a border texel (0 or S+1) copies.
uint2 BorderSource(uint2 p, uint S)
{
    uint e = S + 1;
    bool left = p.x == 0, right = p.x == e, top = p.y == 0, bottom = p.y == e;
    if ((left || right) && (top || bottom))
        return uint2(left ? S : 1, top ? S : 1);
    if (top)    return uint2(e - p.x, 1);
    if (bottom) return uint2(e - p.x, S);
    if (left)   return uint2(1, e - p.y);
    if (right)  return uint2(S, e - p.y);
    return p;
}

float3 TexelDirection(uint2 texel, uint S)
{
    float2 oct = ((float2(texel) + 0.5f) / S) * 2.0f - 1.0f;
    return DDGIOctDecode(oct);
}

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    uint probe = gid.x;
    if (probe >= DDGIProbeCount())
        return; // whole group exits together

    uint rays = min(DDGIRaysPerProbe, (uint)MAX_RAYS);

    // ---- Load this probe's rays into groupshared ----
    if (gi < rays)
    {
        float4 r = RayData[probe * DDGIRaysPerProbe + gi];
        gsRayRadiance[gi] = r.rgb;
        gsRayDistance[gi] = r.w;
        gsRayDir[gi] = DDGIRayDirection(gi);
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 irrOrigin = DDGITileOrigin(probe, DDGI_IRR_TEXELS + 2);
    uint2 distOrigin = DDGITileOrigin(probe, DDGI_DIST_TEXELS + 2);

    // ---- Irradiance: cosine-weighted average radiance (= irradiance / pi) ----
    if (gtid.x < DDGI_IRR_TEXELS && gtid.y < DDGI_IRR_TEXELS)
    {
        float3 dir = TexelDirection(gtid.xy, DDGI_IRR_TEXELS);
        float3 sum = 0.0f;
        float wsum = 0.0f;
        for (uint r = 0; r < rays; ++r)
        {
            if (gsRayDistance[r] < 0.0f)
                continue; // back-face hits carry no light
            float w = max(0.0f, dot(dir, gsRayDir[r]));
            sum += gsRayRadiance[r] * w;
            wsum += w;
        }
        float3 irr = wsum > 1e-6f ? sum / wsum : 0.0f;

        if (DDGIHistoryValid != 0)
        {
            float3 old = DDGIIrradianceTex.Load(int3(irrOrigin + 1 + gtid.xy, 0)).rgb;
            irr = lerp(irr, old, DDGIHysteresis);
        }
        gsIrr[gtid.y * DDGI_IRR_TEXELS + gtid.x] = irr;
    }

    // ---- Distance: mean and mean-squared distance, sharply weighted around the texel ----
    {
        float3 dir = TexelDirection(gtid.xy, DDGI_DIST_TEXELS);
        float2 sum = 0.0f;
        float wsum = 0.0f;
        for (uint r = 0; r < rays; ++r)
        {
            float w = pow(saturate(dot(dir, gsRayDir[r])), 50.0f);
            float d = min(abs(gsRayDistance[r]), DDGIMaxDistStored);
            sum += float2(d, d * d) * w;
            wsum += w;
        }
        float2 moments = wsum > 1e-6f ? sum / wsum : float2(DDGIMaxDistStored, DDGIMaxDistStored * DDGIMaxDistStored);

        if (DDGIHistoryValid != 0)
        {
            float2 old = DDGIDistanceTex.Load(int3(distOrigin + 1 + gtid.xy, 0)).rg;
            moments = lerp(moments, old, DDGIDistHysteresis);
        }
        gsDist[gtid.y * DDGI_DIST_TEXELS + gtid.x] = moments;
    }
    GroupMemoryBarrierWithGroupSync();

    // ---- Write tiles including borders ----
    const uint irrTile = DDGI_IRR_TEXELS + 2;     // 10
    const uint distTile = DDGI_DIST_TEXELS + 2;   // 18

    if (gi < irrTile * irrTile)
    {
        uint2 p = uint2(gi % irrTile, gi / irrTile);
        uint2 s = BorderSource(p, DDGI_IRR_TEXELS) - 1;
        IrradianceOut[irrOrigin + p] = float4(gsIrr[s.y * DDGI_IRR_TEXELS + s.x], 1.0f);
    }

    for (uint k = gi; k < distTile * distTile; k += 256)
    {
        uint2 p = uint2(k % distTile, k / distTile);
        uint2 s = BorderSource(p, DDGI_DIST_TEXELS) - 1;
        DistanceOut[distOrigin + p] = gsDist[s.y * DDGI_DIST_TEXELS + s.x];
    }
}
