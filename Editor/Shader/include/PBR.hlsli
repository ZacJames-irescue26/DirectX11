// Calculates the lighting term for a single G-Buffer texel  
// ----------------------------------------------------------------------------
#define PI 3.141595
#include "LightTypes.hlsli"
float DistributionGGX(float3 N, float3 H, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
	
    float nom = a2;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    denom = PI * denom * denom;

    return nom / denom;
}
// ----------------------------------------------------------------------------
float GeometrySchlickGGX(float NdotV, float roughness)
{
    float r = (roughness + 1.0);
    float k = (r * r) / 8.0;

    float nom = NdotV;
    float denom = NdotV * (1.0 - k) + k;

    return nom / denom;
}
// ----------------------------------------------------------------------------
float GeometrySmith(float3 N, float3 V, float3 L, float roughness)
{
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    float ggx2 = GeometrySchlickGGX(NdotV, roughness);
    float ggx1 = GeometrySchlickGGX(NdotL, roughness);

    return ggx1 * ggx2;
}
// ----------------------------------------------------------------------------
float3 fresnelSchlick(float cosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}
// ----------------------------------------------------------------------------
float3 fresnelSchlickRoughness(float cosTheta, float3 F0, float roughness)
{
    return F0 + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}
// Lighting pixel shader 




float3 EvalPBRLight(
    float3 radiance,
    float3 L,
    float3 V,
    float3 N,
    float3 albedo,
    float roughness,
    float metalness,
    float3 F0
)
{
    float3 H = normalize(V + L);

    float NdotL = max(dot(N, L), 0.0f);
    float NdotV = max(dot(N, V), 0.0f);

    if (NdotL <= 0.0f || NdotV <= 0.0f)
        return float3(0.0f, 0.0f, 0.0f);

    float NDF = DistributionGGX(N, H, roughness);
    float G = GeometrySmith(N, V, L, roughness);
    float3 F = fresnelSchlick(max(dot(H, V), 0.0f), F0);

    float3 numerator = NDF * G * F;
    float denominator = 4.0f * NdotV * NdotL + 0.0001f;
    float3 specular = numerator / denominator;

    float3 kS = F;
    float3 kD = 1.0f - kS;
    kD *= 1.0f - metalness;

    return (kD * albedo / PI + specular) * radiance * NdotL;
}



float3 EvalDirectionalLightPBR(
    GPUDirectionalLight light,
    float3 P,
    float3 N,
    float3 V,
    float3 albedo,
    float roughness,
    float metalness,
    float3 F0
)
{
    // Direction convention:
    // light.Direction = direction the light travels.
    // L = direction from surface toward the light.
    float3 L = normalize(-light.Direction);

    return EvalPBRLight(
        light.Radiance,
        L,
        V,
        N,
        albedo,
        roughness,
        metalness,
        F0
    );
}

float3 EvalPointLightPBR(
    GPUPointLight light,
    float3 P,
    float3 N,
    float3 V,
    float3 albedo,
    float roughness,
    float metalness,
    float3 F0
)
{
    float3 toLight = light.Position - P;
    float dist = length(toLight);

    if (dist <= 0.0001f)
        return float3(0.0f, 0.0f, 0.0f);

    if (dist > light.Radius)
        return float3(0.0f, 0.0f, 0.0f);

    float3 L = toLight / dist;

    // Smooth radius falloff.
    float attenuation = saturate(1.0f - dist / light.Radius);
    attenuation *= attenuation;

    // Optional physical-ish inverse square falloff.
    attenuation /= max(dist * dist, 0.01f);

    float3 radiance = light.Radiance * attenuation;

    return EvalPBRLight(
        radiance,
        L,
        V,
        N,
        albedo,
        roughness,
        metalness,
        F0
    );
}

float3 EvalSpotLightPBR(
    GPUSpotLight light,
    float3 P,
    float3 N,
    float3 V,
    float3 albedo,
    float roughness,
    float metalness,
    float3 F0
)
{
    float3 toLight = light.Position - P;
    float dist = length(toLight);

    if (dist <= 0.0001f)
        return float3(0.0f, 0.0f, 0.0f);

    if (dist > light.Radius)
        return float3(0.0f, 0.0f, 0.0f);

    float3 L = toLight / dist;

    // light.Direction should be the direction the spotlight points/travels.
    float theta = dot(L, normalize(-light.Direction));

    float epsilon = light.InnerCutoff - light.OuterCutoff;
    float spotFactor = saturate((theta - light.OuterCutoff) / max(epsilon, 0.0001f));

    if (spotFactor <= 0.0f)
        return float3(0.0f, 0.0f, 0.0f);

    float attenuation = saturate(1.0f - dist / light.Radius);
    attenuation *= attenuation;
    attenuation /= max(dist * dist, 0.01f);

    float3 radiance = light.Radiance * attenuation * spotFactor;

    return EvalPBRLight(
        radiance,
        L,
        V,
        N,
        albedo,
        roughness,
        metalness,
        F0
    );
}