#include "../../include/GPUSurfel.hlsli"

StructuredBuffer<GPUSurfel> Surfels : register(t0);
StructuredBuffer<float4> ProbePositions : register(t1); // xyz position, w radius
Texture2D<float> ShadowMap : register(t2);
SamplerComparisonState ShadowSampler : register(s0);

RWStructuredBuffer<uint4> ProbeAccum : register(u0);

cbuffer LightCB : register(b0)
{
    float3 LightDirection;
    float  LightIntensity;

    float3 LightColor;
    uint   SurfelCount;

    uint   ProbeCount;
    float  RadianceScale;
    float  ProbeInfluenceRadius;
    float  Padding0;
    float4x4 LightViewProjection;
};
float SampleDirectionalShadowReversedZ(
    float3 worldPos,
    float3 normal,
    float3 lightDir)
{
    // Mirrors DirectionalShadowCalculation_Poisson in DefferedPixel_p.hlsl
    // (the path that renders correct shadows), so the surfels see the same
    // lit/shadowed result as the main lighting pass.
    float4 lightClip = mul(float4(worldPos, 1.0f), LightViewProjection);

    float3 proj = lightClip.xyz / lightClip.w;
    proj = proj * 0.5f + 0.5f;

    // Outside the shadow map counts as lit (deferred pass does the same).
    if (proj.x < 0.0f || proj.x > 1.0f ||
        proj.y < 0.0f || proj.y > 1.0f ||
        proj.z < 0.0f || proj.z > 1.0f)
    {
        return 1.0f;
    }

    float3 L = normalize(-lightDir);
    float bias = max(0.001f * (1.0f - saturate(dot(normalize(normal), L))), 0.0001f);

    return ShadowMap.SampleCmpLevelZero(
        ShadowSampler,
        proj.xy,
        proj.z + bias
    );
}
void AtomicAddRGB(uint index, float3 value)
{
    value = max(value, 0.0f);

    // Clamp only extreme values to avoid uint overflow / speckles (was 1.0, which hid intensity changes).
    value = min(value, 1000.0f.xxx);

    uint3 packed = (uint3)min(value * RadianceScale, 4000000000.0f);

    InterlockedAdd(ProbeAccum[index].x, packed.x);
    InterlockedAdd(ProbeAccum[index].y, packed.y);
    InterlockedAdd(ProbeAccum[index].z, packed.z);
    InterlockedAdd(ProbeAccum[index].w, 1);
}

void AddDirectionalToAmbientCube(
    uint probeIndex,
    float3 direction,
    float3 radiance)
{
    direction = normalize(direction);

    float3 d2 = direction * direction;

    if (direction.x > 0.0f)
        AtomicAddRGB(probeIndex * 6 + 0, radiance * d2.x);
    else
        AtomicAddRGB(probeIndex * 6 + 1, radiance * d2.x);

    if (direction.y > 0.0f)
        AtomicAddRGB(probeIndex * 6 + 2, radiance * d2.y);
    else
        AtomicAddRGB(probeIndex * 6 + 3, radiance * d2.y);

    if (direction.z > 0.0f)
        AtomicAddRGB(probeIndex * 6 + 4, radiance * d2.z);
    else
        AtomicAddRGB(probeIndex * 6 + 5, radiance * d2.z);
}

[numthreads(128, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint surfelIndex = id.x;

    if (surfelIndex >= SurfelCount)
        return;

    GPUSurfel s = Surfels[surfelIndex];

    float3 N = normalize(s.Normal);
    float3 L = normalize(-LightDirection);

    float NoL = saturate(dot(N, L));

    if (NoL <= 0.0f)
        return;

    float shadow = SampleDirectionalShadowReversedZ(
        s.Position,
        N,
        LightDirection
    );

    if (shadow <= 0.001f)
        return;

    // Merged surfels accumulate area, so don't crush them to 0.03.
    // Cap at roughly a MergeDistance (0.2) disc: pi * 0.2^2 ~= 0.125.
    float area = clamp(s.Area, 0.0001f, 0.125f);

    float3 bounce =
        LightColor *
        LightIntensity *
        NoL *
        shadow *
        s.Albedo *
        area;

    float radius = ProbeInfluenceRadius;
    float radius2 = radius * radius;

    // Brute force all probes for now.
    // Later replace this with surfel-to-probe links or a probe grid.
    for (uint probeIndex = 0; probeIndex < ProbeCount; ++probeIndex)
    {
        float3 probePos = ProbePositions[probeIndex].xyz;

        float3 toProbe = probePos - s.Position;
        float dist2 = dot(toProbe, toProbe);

        if (dist2 > radius2)
            continue;

        float dist = sqrt(max(dist2, 0.0001f));
        float3 dirToProbe = toProbe / dist;

        // Surfel emits mostly along its normal.
        float facing = saturate(dot(N, dirToProbe));

        if (facing <= 0.0f)
            continue;

        float falloff = saturate(1.0f - dist / radius);

        float weight =
            facing *
            falloff *
            falloff /
            max(dist2, 0.25f);

        float3 contribution = bounce * weight;

        // Direction light is coming FROM at the probe.
        float3 incomingDir = normalize(s.Position - probePos);

        AddDirectionalToAmbientCube(
            probeIndex,
            incomingDir,
            contribution
        );
    }
}