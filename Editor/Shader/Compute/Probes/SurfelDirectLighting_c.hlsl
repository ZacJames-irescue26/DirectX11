#include "../../include/GPUSurfel.hlsli"
#include "../../include/LightTypes.hlsli"

// Pass 1: light every surfel once (direct sun light only).
// Output: outgoing radiance per surfel, read by GatherProbeBricks_c.

StructuredBuffer<GPUSurfel> Surfels : register(t0);
Texture2D<float> ShadowMap : register(t1);
StructuredBuffer<GPUPointLight> PointLights : register(t2);
StructuredBuffer<GPUSpotLight>  SpotLights  : register(t3);
SamplerComparisonState ShadowSampler : register(s0);

RWStructuredBuffer<float4> SurfelRadiance : register(u0);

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

cbuffer LocalLightsCB : register(b1)
{
    uint  PointLightCount;
    uint  SpotLightCount;
    float LocalLightGIScale;
    float LocalLightsPad;
};

// Same falloff as EvalPointLightPBR / EvalSpotLightPBR in PBR.hlsli,
// with a Lambert term (surfels are treated as diffuse).
// No shadows: point/spot lights don't have shadow maps yet.
float3 EvalPointLightSurfel(GPUPointLight light, float3 P, float3 N)
{
    float3 toLight = light.Position - P;
    float dist = length(toLight);
    if (dist <= 0.0001f || dist > light.Radius)
        return 0.0f;

    float3 L = toLight / dist;
    float NoL = saturate(dot(N, L));
    if (NoL <= 0.0f)
        return 0.0f;

    float attenuation = saturate(1.0f - dist / light.Radius);
    attenuation *= attenuation;
    attenuation /= max(dist * dist, 0.01f);

    return light.Radiance * attenuation * NoL;
}

float3 EvalSpotLightSurfel(GPUSpotLight light, float3 P, float3 N)
{
    float3 toLight = light.Position - P;
    float dist = length(toLight);
    if (dist <= 0.0001f || dist > light.Radius)
        return 0.0f;

    float3 L = toLight / dist;
    float NoL = saturate(dot(N, L));
    if (NoL <= 0.0f)
        return 0.0f;

    float theta = dot(L, normalize(-light.Direction));
    float epsilon = light.InnerCutoff - light.OuterCutoff;
    float spotFactor = saturate((theta - light.OuterCutoff) / max(epsilon, 0.0001f));
    if (spotFactor <= 0.0f)
        return 0.0f;

    float attenuation = saturate(1.0f - dist / light.Radius);
    attenuation *= attenuation;
    attenuation /= max(dist * dist, 0.01f);

    return light.Radiance * attenuation * spotFactor * NoL;
}

// Same mapping as DirectionalShadowCalculation_Poisson in DefferedPixel_p.hlsl.
float SampleDirectionalShadow(float3 worldPos, float3 normal, float3 lightDir)
{
    float4 lightClip = mul(float4(worldPos, 1.0f), LightViewProjection);

    float3 proj = lightClip.xyz / lightClip.w;
    proj = proj * 0.5f + 0.5f;

    if (proj.x < 0.0f || proj.x > 1.0f ||
        proj.y < 0.0f || proj.y > 1.0f ||
        proj.z < 0.0f || proj.z > 1.0f)
    {
        return 1.0f; // outside the shadow map = lit
    }

    float3 L = normalize(-lightDir);
    float bias = max(0.001f * (1.0f - saturate(dot(normalize(normal), L))), 0.0001f);

    return ShadowMap.SampleCmpLevelZero(ShadowSampler, proj.xy, proj.z + bias);
}

[numthreads(128, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= SurfelCount)
        return;

    GPUSurfel s = Surfels[i];

    float3 N = normalize(s.Normal);
    float3 L = normalize(-LightDirection);
    float NoL = saturate(dot(N, L));

    float3 irradiance = 0.0f;

    // Sun
    if (NoL > 0.0f)
    {
        float shadow = SampleDirectionalShadow(s.Position, N, LightDirection);
        irradiance += LightColor * LightIntensity * NoL * shadow;
    }

    // Point / spot lights
    float3 localLight = 0.0f;
    for (uint p = 0; p < PointLightCount; ++p)
        localLight += EvalPointLightSurfel(PointLights[p], s.Position, N);

    for (uint q = 0; q < SpotLightCount; ++q)
        localLight += EvalSpotLightSurfel(SpotLights[q], s.Position, N);

    irradiance += localLight * LocalLightGIScale;

    float3 radiance = irradiance * s.Albedo;

    // Always write so nothing stale is left over from last frame.
    SurfelRadiance[i] = float4(radiance, 1.0f);
}
