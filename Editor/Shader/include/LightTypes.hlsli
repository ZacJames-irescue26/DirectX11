#pragma once

struct GPUDirectionalLight
{
    float3 Radiance;
	bool CastShadows;
	float3 Direction;
	bool SoftShadows;
	
};


struct GPUPointLight
{

    float3 Radiance;
    float MinRadius;
    float3 Position;
    float Radius;
    uint CastsShadows;
    uint SoftShadows;
    float Falloff;
    uint pad;
};

struct GPUSpotLight
{

    float3 Radiance;
    float Radius;
    float3 Direction;
    float InnerCutoff;
    float3 Position;
    float OuterCutoff;
    uint CastsShadows;
    uint SoftShadows;
    float Falloff;
    uint pad;
};


