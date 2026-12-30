#ifndef DDGI_COMMON_HLSLI
#define DDGI_COMMON_HLSLI

// DDGI probe volume: shared by the DDGI compute passes and the deferred lighting shader.
//
// Before including, define (defaults shown):
//   DDGI_CB_REGISTER          b1
//   DDGI_IRRADIANCE_REGISTER  t3    irradiance atlas (RGBA16F, 8x8 texels + 1 border per probe)
//   DDGI_DISTANCE_REGISTER    t4    distance atlas   (RG16F, 16x16 texels + 1 border per probe)
//   DDGI_SAMPLER_REGISTER     s0    linear clamp sampler
//   (or define DDGI_SAMPLER as the name of an existing linear-clamp sampler)

#ifndef DDGI_CB_REGISTER
#define DDGI_CB_REGISTER b1
#endif
#ifndef DDGI_IRRADIANCE_REGISTER
#define DDGI_IRRADIANCE_REGISTER t3
#endif
#ifndef DDGI_DISTANCE_REGISTER
#define DDGI_DISTANCE_REGISTER t4
#endif
#ifndef DDGI_SAMPLER_REGISTER
#define DDGI_SAMPLER_REGISTER s0
#endif

#define DDGI_IRR_TEXELS 8
#define DDGI_DIST_TEXELS 16

cbuffer DDGIVolumeCB : register(DDGI_CB_REGISTER)
{
    float3 DDGIGridMin;        // position of probe (0,0,0)
    float  DDGISpacing;

    uint3  DDGICounts;         // probes per axis
    uint   DDGITilesPerRow;    // probes per row in the atlases

    float2 DDGIIrrAtlasSize;   // pixels
    float2 DDGIDistAtlasSize;

    float  DDGINormalBias;     // world units: push the lookup point off the surface
    float  DDGIViewBias;       // world units: and towards the camera
    uint   DDGIEnabled;
    uint   DDGIRaysPerProbe;

    float  DDGIMaxRayDistance; // trace distance
    float  DDGIMaxDistStored;  // distances are clamped to this in the distance atlas
    float  DDGIHysteresis;     // irradiance history weight (0.97 = slow, smooth)
    float  DDGIDistHysteresis;

    float3 DDGISkyColor;       // radiance of rays that miss (already multiplied by intensity)
    uint   DDGIHistoryValid;   // 0 = first frame after a reset (no history to blend / bounce)

    float3 DDGISunDir;         // direction the sun light travels
    uint   DDGIMaxSteps;

    float3 DDGISunRadiance;
    float  DDGIBounceScale;    // multi-bounce strength (1 = physical)

    float4x4 DDGIRayRotation;  // random rotation of the ray pattern, changes every frame
};

Texture2D<float4> DDGIIrradianceTex : register(DDGI_IRRADIANCE_REGISTER);
Texture2D<float2> DDGIDistanceTex   : register(DDGI_DISTANCE_REGISTER);
#ifdef DDGI_SAMPLER
// Reuse a sampler the including shader already declares (avoids two samplers on one register).
#define DDGISampler DDGI_SAMPLER
#else
SamplerState      DDGISampler       : register(DDGI_SAMPLER_REGISTER);
#endif

// ---- Octahedral mapping: unit direction <-> [-1,1]^2 ----
float2 DDGISignNotZero(float2 v)
{
    return float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
}

float2 DDGIOctEncode(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    float2 p = n.xy;
    if (n.z < 0.0f)
        p = (1.0f - abs(p.yx)) * DDGISignNotZero(p);
    return p;
}

float3 DDGIOctDecode(float2 p)
{
    float3 n = float3(p, 1.0f - abs(p.x) - abs(p.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * DDGISignNotZero(n.xy);
    return normalize(n);
}

// Evenly spread directions on the sphere.
float3 DDGISphericalFibonacci(float i, float n)
{
    const float PHI = 1.6180339887f;
    float phi = 6.28318530718f * frac(i * (PHI - 1.0f));
    float cosTheta = 1.0f - (2.0f * i + 1.0f) / n;
    float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
    return float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

float3 DDGIRayDirection(uint rayIndex)
{
    float3 d = DDGISphericalFibonacci((float)rayIndex, (float)DDGIRaysPerProbe);
    return normalize(mul(d, (float3x3)DDGIRayRotation));
}

// ---- Probe indexing (same layout as CreateProbeGrid: x + y*cx + z*cx*cy) ----
uint DDGIProbeIndex(int3 c)
{
    return (uint)c.x + (uint)c.y * DDGICounts.x + (uint)c.z * DDGICounts.x * DDGICounts.y;
}

int3 DDGIProbeCoords(uint index)
{
    uint x = index % DDGICounts.x;
    uint y = (index / DDGICounts.x) % DDGICounts.y;
    uint z = index / (DDGICounts.x * DDGICounts.y);
    return int3(x, y, z);
}

float3 DDGIProbePosition(int3 c)
{
    return DDGIGridMin + float3(c) * DDGISpacing;
}

uint DDGIProbeCount()
{
    return DDGICounts.x * DDGICounts.y * DDGICounts.z;
}

// Top-left pixel of a probe's tile (including its 1-texel border).
uint2 DDGITileOrigin(uint probeIndex, uint texelsWithBorder)
{
    return uint2(probeIndex % DDGITilesPerRow, probeIndex / DDGITilesPerRow) * texelsWithBorder;
}

float2 DDGIAtlasUV(uint probeIndex, float3 dir, uint texels, float2 atlasSize)
{
    float2 oct = DDGIOctEncode(dir) * 0.5f + 0.5f;               // 0..1 inside the interior
    float2 pixel = float2(DDGITileOrigin(probeIndex, texels + 2)) + 1.0f + oct * texels;
    return pixel / atlasSize;
}

// ---- Irradiance lookup ----
// Returns irradiance / pi, so diffuse light = albedo * result (same convention as before).
// P: world position, N: surface normal, V: direction from the surface to the camera/ray origin.
float3 DDGIGetIrradiance(float3 P, float3 N, float3 V)
{
    if (DDGIEnabled == 0 || DDGISpacing <= 0.0f)
        return 0.0f;

    float3 biasedP = P + N * DDGINormalBias + V * DDGIViewBias;

    int3 maxC = int3(DDGICounts) - 1;
    float3 g = (biasedP - DDGIGridMin) / DDGISpacing;
    int3 base = clamp(int3(floor(g)), int3(0, 0, 0), max(maxC - 1, int3(0, 0, 0)));
    float3 alpha = saturate(g - float3(base));

    float3 sum = 0.0f;
    float wsum = 0.0f;

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        int3 off = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        int3 c = min(base + off, maxC);
        uint probe = DDGIProbeIndex(c);
        float3 probePos = DDGIProbePosition(c);

        // Trilinear weight
        float3 tri = lerp(1.0f - alpha, alpha, float3(off));
        float w = tri.x * tri.y * tri.z;

        // Probes behind the surface count for less (soft, never zero)
        float3 toProbe = normalize(probePos - P);
        float backface = (dot(toProbe, N) + 1.0f) * 0.5f;
        w *= backface * backface + 0.2f;

        // Visibility (Chebyshev test against the probe's stored distances): a probe on the
        // other side of a wall saw that wall closer than this point, so it gets ~0 weight.
        float3 probeToPoint = biasedP - probePos;
        float d = length(probeToPoint);
        float2 moments = DDGIDistanceTex.SampleLevel(DDGISampler,
            DDGIAtlasUV(probe, probeToPoint / max(d, 1e-4f), DDGI_DIST_TEXELS, DDGIDistAtlasSize), 0).rg;
        float cheb = 1.0f;
        if (d > moments.x)
        {
            float variance = abs(moments.y - moments.x * moments.x);
            float diff = d - moments.x;
            cheb = variance / (variance + diff * diff);
            cheb = cheb * cheb * cheb;
        }
        w *= max(cheb, 0.05f);

        // Crush tiny weights so they don't leak (RTXGI trick)
        const float crush = 0.2f;
        if (w < crush)
            w *= w * w / (crush * crush);

        float3 irr = DDGIIrradianceTex.SampleLevel(DDGISampler,
            DDGIAtlasUV(probe, N, DDGI_IRR_TEXELS, DDGIIrrAtlasSize), 0).rgb;

        sum += irr * w;
        wsum += w;
    }

    return wsum > 1e-6f ? sum / wsum : 0.0f;
}

#endif
