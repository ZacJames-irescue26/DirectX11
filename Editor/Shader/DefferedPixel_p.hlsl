#include "include/GPUProbe.hlsli"
#include "include/PBR.hlsli"
// Textures 


Texture2D NormalTexture: register( t0);  
Texture2D DiffuseAlbedoTexture: register( t1);  
Texture2D SpecularAlbedoTexture: register( t2);  
Texture2D PositionTexture: register( t3); 
TextureCube irradianceMap : register(t4);
TextureCube SkyBoxMap : register(t5);
TextureCube prefilterMap : register(t6);
Texture2D brdfLUT : register(t7);
Texture2D Depthtexture0 : register(t8);
Texture2D Depthtexture1 : register(t9);
Texture2D Depthtexture2 : register(t10);
Texture2D Depthtexture3 : register(t11);
Texture2D DepthBuffer : register(t12);
Texture2D DirectionalSM : register(t13);

StructuredBuffer<GPUProbe> Probes : register(t14);
Texture2D Lightmap : register(t15);
StructuredBuffer<GPUPointLight> PointLights : register(t16);
StructuredBuffer<GPUSpotLight> SpotLights : register(t17);
Texture2D<float> RTShadowMask : register(t18); // ray-traced sun visibility (1 = lit), see RayTracedShadowPass

SamplerState objSamplerState : SAMPLER : register(s0);
SamplerState irradianceSamplerstate : SAMPLER: register(s1);
SamplerComparisonState ShadowSampler : register(s2);
SamplerState LightmapSampler : SAMPLER : register(s3);


// Constants 

#define NUM_CASCADES 4

cbuffer LightParams : register(b0)
{   
    float3 LightColor;
    float padding;
    float3 LightDirection;
    float farPlane;
    float4 cascadePlaneDistances;
    float4x4 LightSpaceMatrices0;
    float4x4 LightSpaceMatrices1;
    float4x4 LightSpaceMatrices2;
    float4x4 LightSpaceMatrices3;
    float4x4 LSMDirectionalShadow;
    
}; 



cbuffer CameraParams : register(b1) 
{  
    float4x4 InvProj;
    float4x4 InvView;
    float4x4 View;
    float3 CameraPos; 
    float padding2;
};  

cbuffer ProbeVolumeCB : register(b2)
{
    uint ProbeCount;
    uint UseGI;
    uint ShowGIOnly;
    float GIIntensity;

    float3 GridMin;
    float GridSpacing;

    uint3 GridCount;
    float GINormalBias;
};

cbuffer DirectionalLightCB : register(b3)
{
    GPUDirectionalLight DirLight;
}
cbuffer LightCountCB : register(b4)
{
    uint PointLightCount;
    uint SpotLightCount;
    uint HasLightMap;
    float LightCountPadding;
};
struct CastLight
{
    float3 intensity;
    float padding;
    float3 position;
    float padding1;
    float3 direction;
    float cutOff;
};

float3 ReconstructWorldPos(float2 uv)
{
    float d = DepthBuffer.Sample(objSamplerState, uv).r;
    
    float2 ndcXY = uv * 2.0f - 1.0f;
    float ndcZ = d * 2.0f - 1.0f;

    float4 clipPos = float4(ndcXY, ndcZ, 1.0f);
    float4 world = mul(clipPos, mul(InvProj, InvView));
    return world.xyz / world.w;
}

float ShadowCalculation(float3 fragPosWorld, float3 normal)
{
    float3 fragPosView = mul(float4(fragPosWorld, 1.0f), View).xyz;
    float viewZ = fragPosView.z;

    int cascadeIndex = NUM_CASCADES - 1;

    if (viewZ < cascadePlaneDistances.x)
        cascadeIndex = 0;
    else if (viewZ < cascadePlaneDistances.y)
        cascadeIndex = 1;
    else if (viewZ < cascadePlaneDistances.z)
        cascadeIndex = 2;
    else
        cascadeIndex = 3;

    float4x4 LightSpaceMatrices[NUM_CASCADES] =
    {
        LightSpaceMatrices0,
        LightSpaceMatrices1,
        LightSpaceMatrices2,
        LightSpaceMatrices3
    };

    float4 fragLightSpace =
        mul(float4(fragPosWorld, 1.0f), LightSpaceMatrices[cascadeIndex]);

    float3 projCoords = fragLightSpace.xyz / fragLightSpace.w;
    projCoords = projCoords * 0.5f + 0.5f;

    if (projCoords.x < 0.0f || projCoords.x > 1.0f ||
        projCoords.y < 0.0f || projCoords.y > 1.0f ||
        projCoords.z < 0.0f || projCoords.z > 1.0f)
    {
        return 0.0f;
    }

    float mapDepth = 0.0f;

    switch (cascadeIndex)
    {
    case 0:
        mapDepth = Depthtexture0.Sample(objSamplerState, projCoords.xy).r;
        break;
    case 1:
        mapDepth = Depthtexture1.Sample(objSamplerState, projCoords.xy).r;
        break;
    case 2:
        mapDepth = Depthtexture2.Sample(objSamplerState, projCoords.xy).r;
        break;
    case 3:
        mapDepth = Depthtexture3.Sample(objSamplerState, projCoords.xy).r;
        break;
    }

    float bias = 0.0005f;

    return projCoords.z > mapDepth + bias ? 1.0f : 0.0f;
}
float4 DebugCascadeIndex(float3 worldPos)
{
    float3 viewPos = mul(float4(worldPos, 1.0f), View).xyz;

    float viewZ = viewPos.z;
    // If your viewZ debug is negative, use:
    // float viewZ = -viewPos.z;

    if (viewZ < cascadePlaneDistances.x)
        return float4(1, 0, 0, 1); // red

    if (viewZ < cascadePlaneDistances.y)
        return float4(0, 1, 0, 1); // green

    if (viewZ < cascadePlaneDistances.z)
        return float4(0, 0, 1, 1); // blue

    return float4(1, 1, 0, 1); // yellow
}
static const float2 poissonDisk[16] =
{
    float2(-0.94201624, -0.39906216),
   float2(0.94558609, -0.76890725),
   float2(-0.094184101, -0.92938870),
   float2(0.34495938, 0.29387760),
   float2(-0.91588581, 0.45771432),
   float2(-0.81544232, -0.87912464),
   float2(-0.38277543, 0.27676845),
   float2(0.97484398, 0.75648379),
   float2(0.44323325, -0.97511554),
   float2(0.53742981, -0.47373420),
   float2(-0.26496911, -0.41893023),
   float2(0.79197514, 0.19090188),
   float2(-0.24188840, 0.99706507),
   float2(-0.81409955, 0.91437590),
   float2(0.19984126, 0.78641367),
   float2(0.14383161, -0.14100790)
};

float DirectionalShadowCalculation_Poisson(float3 P_ws, float3 N, float3 lightDir)
{
    float4 lsH = mul(float4(P_ws, 1.0f), LSMDirectionalShadow);

    float3 proj = lsH.xyz / lsH.w;
    proj = proj * 0.5f + 0.5f;

    if (proj.x < 0.0f || proj.x > 1.0f ||
        proj.y < 0.0f || proj.y > 1.0f ||
        proj.z < 0.0f || proj.z > 1.0f)
    {
        return 0.0f;
    }

    float3 L = normalize(-LightDirection);
    float bias = max(0.001f * (1.0f - saturate(dot(normalize(N), L))), 0.0001f);

    uint width, height;
    DirectionalSM.GetDimensions(width, height);
    float2 texel = 1.0f / float2(width, height);

    float visibility = 0.0f;
    float radius = 3.0f;

    [unroll]
        for (int i = 0; i < 16; ++i)
        {
            float2 offset = poissonDisk[i] * texel * radius;

            visibility += DirectionalSM.SampleCmpLevelZero(
                ShadowSampler,
                proj.xy + offset,   // offset goes here
                proj.z + bias       // reversed depth bias
            );
        }

    visibility /= 16.0f;

    return 1.0f - visibility;
}
float SampleCascadeShadowMap(int cascadeIndex, float2 uv, float compareDepth)
{
    switch (cascadeIndex)
    {
    case 0:
        return Depthtexture0.SampleCmpLevelZero(
            ShadowSampler,
            uv,
            compareDepth
        );

    case 1:
        return Depthtexture1.SampleCmpLevelZero(
            ShadowSampler,
            uv,
            compareDepth
        );

    case 2:
        return Depthtexture2.SampleCmpLevelZero(
            ShadowSampler,
            uv,
            compareDepth
        );

    case 3:
        return Depthtexture3.SampleCmpLevelZero(
            ShadowSampler,
            uv,
            compareDepth
        );
    }

    return 1.0f; // default lit
}
float ShadowCalculationCSM_Reversed(float3 fragPosWorld, float3 normal)
{
    float3 fragPosView = mul(float4(fragPosWorld, 1.0f), View).xyz;

    // This is camera view depth for choosing cascade.
    // This is separate from shadow-map reversed depth.
    float viewZ = fragPosView.z;

    int cascadeIndex = NUM_CASCADES - 1;

    if (viewZ < cascadePlaneDistances.x)
        cascadeIndex = 0;
    else if (viewZ < cascadePlaneDistances.y)
        cascadeIndex = 1;
    else if (viewZ < cascadePlaneDistances.z)
        cascadeIndex = 2;
    else
        cascadeIndex = 3;

    float4x4 LightSpaceMatrices[NUM_CASCADES] =
    {
        LightSpaceMatrices0,
        LightSpaceMatrices1,
        LightSpaceMatrices2,
        LightSpaceMatrices3
    };

    float4 fragLightSpace = mul(
        float4(fragPosWorld, 1.0f),
        LightSpaceMatrices[cascadeIndex]
    );

    float3 projCoords = fragLightSpace.xyz / fragLightSpace.w;
    projCoords = projCoords * 0.5f + 0.5f;

    if (projCoords.x < 0.0f || projCoords.x > 1.0f ||
        projCoords.y < 0.0f || projCoords.y > 1.0f ||
        projCoords.z < 0.0f || projCoords.z > 1.0f)
    {
        return 0.0f;
    }

    Texture2D shadowMaps[NUM_CASCADES] =
    {
        Depthtexture0,
        Depthtexture1,
        Depthtexture2,
        Depthtexture3
    };

    float3 L = normalize(-LightDirection);
    float3 N = normalize(normal);

    float bias = max(0.001f * (1.0f - saturate(dot(N, L))), 0.0001f);

    uint width, height;
    float2 texelSize = 1.0f / float2(2048, 2048);

    float visibility = 0.0f;

    [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            [unroll]
            for (int y = -1; y <= 1; ++y)
            {
                float2 uv = projCoords.xy + float2(x, y) * texelSize;

                visibility += SampleCascadeShadowMap(
                    cascadeIndex,
                    uv,
                    projCoords.z + bias
                );
            }
        }

    visibility /= 9.0f;

    return 1.0f - visibility;
}
float3 Eval_CastLight(const CastLight light, const float3 Pos, const float3 N)
{
    // check if lighting is inside the spotlight cone
    float3 lightDir = normalize(light.position - Pos);
    float theta = dot(lightDir, normalize(-light.direction));
    if (theta > light.cutOff)
    {
        float incoming_cos = max(dot(lightDir, N), 0);
        float dist = length(light.position - Pos);
        float softedge = (theta - light.cutOff) / (1 - light.cutOff);
        float3 radiance = softedge * light.intensity * incoming_cos / (dist * dist);
        return radiance;
    }
    return float3(0, 0, 0);
}

float3 Eval_ParalLight(float3 lightdir, const float3 N)
{
    float3 L = normalize(lightdir); // Light direction *to* the surface
    float NdotL = max(dot(N, L), 0.0);
    return LightColor * NdotL;
}


// Helper function for extracting G-Buffer attributes  
//void GetGBufferAttributes(
//    in float2 screenPos,
//    out float3 normal,
//    out float3 position,
//    out float3 diffuseAlbedo,
//    out float Rough,
//    out float2 LightTexcoords
//)
//{
//    normal = NormalTexture.Sample(objSamplerState, screenPos).xyz;
//    position = PositionTexture.Sample(objSamplerState, screenPos).xyz;
//    diffuseAlbedo = DiffuseAlbedoTexture.Sample(objSamplerState, screenPos).xyz;
//
//    float4 rghtexcoord = SpecularAlbedoTexture.Sample(objSamplerState, screenPos);
//
//    Rough = rghtexcoord.x;
//    LightTexcoords = rghtexcoord.yz;
//}

void GetGBufferAttributes(
    int2 pixelCoord,
    out float3 normal,
    out float3 position,
    out float3 diffuseAlbedo,
    out float roughness,
    out float2 lightUV
)
{
    normal = NormalTexture.Load(int3(pixelCoord, 0)).xyz;
    position = PositionTexture.Load(int3(pixelCoord, 0)).xyz;
    diffuseAlbedo = DiffuseAlbedoTexture.Load(int3(pixelCoord, 0)).xyz;

    float4 packed = SpecularAlbedoTexture.Load(int3(pixelCoord, 0));

    roughness = packed.x;
    lightUV = packed.yz;
}


struct FSInput
{

	float4 outPosition : SV_POSITION;
	float2 OutTexCoord : TEXCOORD;

};
// World-space direction of the camera ray through this pixel (for the sky).
// Doesn't read depth: unprojects a point at an arbitrary depth and takes the
// direction from the camera to it.
float3 ViewRayDirection(float2 uv)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 view = mul(float4(ndc, 0.5f, 1.0f), InvProj);
    view /= view.w;
    float3 world = mul(view, InvView).xyz;
    return normalize(world - CameraPos);
}

float3 ReconstructWorldPosFromDepth(float2 uv)
{
    float depth = DepthBuffer.Sample(objSamplerState, uv).r;

    // If this is sky/background, skip it.
    // Reversed depth clears to 0.
    if (depth <= 0.000001f)
        return float3(0, 0, 0);

    // DirectX NDC:
    // x,y = -1..1
    // z   = 0..1
    float2 ndc;
    ndc.x = uv.x * 2.0f - 1.0f;
    ndc.y = 1.0f - uv.y * 2.0f;

    float4 clip = float4(ndc, depth, 1.0f);

    float4 view = mul(clip, InvProj);
    view /= view.w;

    float4 world = mul(view, InvView);
    return world.xyz;
}
float LinearizeDepth(float d)
{
    // d ? [0,1], nearPlane & farPlane in view-space units
    // formula: viewZ = near*far / (far - d*(far - near))
    return (0.1 * 50) /
           (50 - d * (50 - 0.1));
}

// 2) Reconstruct full view-space (or world-space) position
float3 ReconstructViewPos(float2 uv)
{
    // sample the stored depth
    float dNonLin = DepthBuffer.Sample(objSamplerState, uv).r;

    // linear view-space Z
    float viewZ = LinearizeDepth(dNonLin);

    // reconstruct clip-space XY ? [–1,1]
    float2 ndcXY = uv * 2.0f - 1.0f;

    // build a clip-space position (w = 1 after proj)
    float4 clipPos = float4(ndcXY, dNonLin, 1.0f);

    // unproject into view space
    float4 viewH = mul(clipPos, InvView);
    viewH /= viewH.w;

    // view-space position is viewH.xyz
    return viewH.xyz;
}



GPUProbe FindNearestProbe(uint ProbeCount, float3 worldPos)
{
    float bestDist = 9999999.0f;
    uint bestIndex = 0;

    for (uint i = 0; i < ProbeCount; ++i)
    {
        float d = dot(Probes[i].Position - worldPos, Probes[i].Position - worldPos);

        if (d < bestDist)
        {
            bestDist = d;
            bestIndex = i;
        }
    }

    return Probes[bestIndex];
}
float4 main_debugCascade(float3 position)
{
    // 1) compute view-space Z as before
    float viewZ = -mul(float4(position, 1), View).z;

    // 2) normalize to [0,1] for our gradient
    float g = saturate(viewZ / 100);

    // 3) define split distances (in the same units as viewZ!)
    float splits[4] =
    {
        cascadePlaneDistances.x,
        cascadePlaneDistances.y,
        cascadePlaneDistances.z,
        cascadePlaneDistances.w
    };

    // 4) remap splits into [0,1] as well
    float s0 = splits[0] / 100;
    float s1 = splits[1] / 100;
    float s2 = splits[2] / 100;
    float s3 = splits[3] / 100;

    // 5) if g is within ±epsilon of a split, draw a bright line
    const float eps = 0.002; // tweak thickness
    if (abs(g - s0) < eps)
        return float4(1, 0, 0, 0); // red
    if (abs(g - s1) < eps)
        return float4(0, 1, 0, 0); // green
    if (abs(g - s2) < eps)
        return float4(0, 0, 1, 0); // blue
    if (abs(g - s3) < eps)
        return float4(1, 1, 0, 0); // yellow

    // 6) otherwise just show the gradient
    return float4(g, g, g, 1);
}

float4 main_debugViewZ(float3 worldPos)
{
   
    // visualize raw world-space Z
    float v = saturate((worldPos.z + 1) * 0.5);
    // (assumes your scene’s Z ? [–1,+1]; tweak as needed)
    return float4(v, v, v, 1);
}
// Ray-traced probe GI (DDGIPass): atlases at t19/t20, volume constants at b5.
#define DDGI_CB_REGISTER b5
#define DDGI_IRRADIANCE_REGISTER t19
#define DDGI_DISTANCE_REGISTER t20
#define DDGI_SAMPLER irradianceSamplerstate
#include "include/DDGICommon.hlsli"

// Smooth GI: trilinear blend of the 8 probes of the grid cell around P.
// Index layout matches CreateProbeGrid: x + y*cx + z*cx*cy.
float3 SampleProbeGITrilinear(float3 P, float3 N)
{
    if (ProbeCount == 0 || GridSpacing <= 0.0f)
        return 0.0f;

    // Push the sample point off the surface a bit: reduces leaking and
    // stops walls snapping to the probe that sits behind them.
    float3 samplePos = P + N * (GridSpacing * GINormalBias);

    int3 maxIdx = int3(GridCount) - 1;
    float3 g = clamp((samplePos - GridMin) / GridSpacing, 0.0f, float3(maxIdx));
    int3 base = min(int3(floor(g)), max(maxIdx - 1, 0));
    float3 t = saturate(g - float3(base));

    float3 gi = 0.0f;
    float weightSum = 0.0f;
    float3 giAll = 0.0f;      // fallback if every neighbour probe is invalid
    float weightSumAll = 0.0f;

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        int3 off = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        int3 c = min(base + off, maxIdx);

        uint idx = (uint)c.x + (uint)c.y * GridCount.x + (uint)c.z * GridCount.x * GridCount.y;
        if (idx >= ProbeCount)
            continue;

        float3 tw = lerp(1.0f - t, t, float3(off));
        float w = tw.x * tw.y * tw.z;

        // Down-weight probes behind the surface (soft, so it never hits zero).
        float3 toProbe = normalize(Probes[idx].Position - P + 1e-4f);
        float facing = dot(toProbe, N) * 0.5f + 0.5f;
        w *= facing * facing + 0.05f;

        float3 s = SampleAmbientCube(Probes[idx], N);
        giAll += s * w;
        weightSumAll += w;

        // Pad0 = 1 for valid probes, 0 for probes inside geometry (set at bake).
        float valid = Probes[idx].Pad0;
        gi += s * w * valid;
        weightSum += w * valid;
    }

    if (weightSum > 0.0001f)
        return gi / weightSum;
    return giAll / max(weightSumAll, 0.0001f);
}

float3 SampleProbeGI4(float3 P, float3 N)
{
    uint bestIndex[4] = { 0, 0, 0, 0 };
    float bestDist[4] =
    {
        3.402823e38f,
        3.402823e38f,
        3.402823e38f,
        3.402823e38f
    };

    for (uint i = 0; i < ProbeCount; ++i)
    {
        float3 d = Probes[i].Position.xyz - P;
        float distSq = dot(d, d);

        if (distSq < bestDist[3])
        {
            bestDist[3] = distSq;
            bestIndex[3] = i;

            for (int j = 3; j > 0; --j)
            {
                if (bestDist[j] < bestDist[j - 1])
                {
                    float td = bestDist[j - 1];
                    bestDist[j - 1] = bestDist[j];
                    bestDist[j] = td;

                    uint ti = bestIndex[j - 1];
                    bestIndex[j - 1] = bestIndex[j];
                    bestIndex[j] = ti;
                }
            }
        }
    }

    float3 gi = 0.0f;
    float weightSum = 0.0f;

    [unroll]
        for (int k = 0; k < 4; ++k)
        {
            float w = 1.0f / max(bestDist[k], 0.25f);

            gi += SampleAmbientCube(Probes[bestIndex[k]], N) * w;
            weightSum += w;
        }

    return gi / max(weightSum, 0.0001f);
}
// Reads the ray-traced shadow mask. At reduced resolution, blends the 4 nearest mask
// texels weighted by bilinear position AND by how close each texel's surface is to this
// pixel's surface plane, so shadow edges stay sharp and don't bleed across depth jumps.
float SampleRTShadow(int2 pixelCoord, float3 P, float3 N, int ds)
{
    if (ds <= 1)
        return RTShadowMask.Load(int3(pixelCoord, 0));

    uint mw, mh;
    RTShadowMask.GetDimensions(mw, mh);
    int2 maxC = int2(mw, mh) - 1;

    // Mask texel i was traced at full-res pixel i * ds.
    float2 lowPos = float2(pixelCoord) / ds;
    int2 base = int2(floor(lowPos));
    float2 f = lowPos - float2(base);

    // Plane-distance tolerance grows with distance from the camera.
    float scale = 1.0f / max(0.01f * length(P - CameraPos), 0.001f);

    float sum = 0.0f;
    float wsum = 0.0f;
    float nearest = RTShadowMask.Load(int3(clamp(int2(round(lowPos)), 0, maxC), 0));

    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        int2 off = int2(i & 1, i >> 1);
        int2 c = clamp(base + off, 0, maxC);

        float bw = (off.x ? f.x : 1.0f - f.x) * (off.y ? f.y : 1.0f - f.y);

        float3 Pc = PositionTexture.Load(int3(c * ds, 0)).xyz;
        float planeDist = abs(dot(N, Pc - P));
        float geo = all(Pc == 0.0f) ? 0.0f : exp(-planeDist * scale);

        float w = bw * geo;
        sum += RTShadowMask.Load(int3(c, 0)) * w;
        wsum += w;
    }

    return wsum > 1e-4f ? sum / wsum : nearest;
}

float4 main(FSInput screenPos) : SV_Target0
{
   int2 pixelCoord = int2(screenPos.outPosition.xy);

    float3 N, P, albedo;
    float roughness;
    float2 lightUV;

    GetGBufferAttributes(
        pixelCoord,
        N,
        P,
        albedo,
        roughness,
        lightUV
    );

    // P comes straight from the G-buffer position texture (exact world position,
    // the same one the ray-traced shadow pass traces from). It used to be replaced by
    // a reconstruction from the depth buffer, which went wrong when depth was off.
    // P = ReconstructWorldPosFromDepth(screenPos.OutTexCoord);

    // Sky: the position target is cleared to 0.
    if (all(P == 0.0f))
    {
        return SkyBoxMap.Sample(
            irradianceSamplerstate,
            ViewRayDirection(screenPos.OutTexCoord)
        );
    }

    N = normalize(N);
    float metalness = 0.0f;

    float3 V = normalize(CameraPos - P);
    float3 R = reflect(-V, N);

    float3 F0 = float3(0.04f, 0.04f, 0.04f);
    F0 = lerp(F0, albedo, metalness);

    // ------------------------------------------------------------
    // Direct lighting
    // ------------------------------------------------------------

    float3 dirLo = EvalDirectionalLightPBR(
        DirLight,
        P,
        N,
        V,
        albedo,
        roughness,
        metalness,
        F0
    );

    float3 dirL = normalize(-DirLight.Direction);

    // LightCountPadding carries the ray-traced shadow mask's downscale (0 = RT shadows off).
    float shadow;
    if (LightCountPadding > 0.5f)
    {
        int ds = max((int)LightCountPadding, 1);
        shadow = 1.0f - SampleRTShadow(pixelCoord, P, N, ds);
    }
    else
    {
        shadow = DirectionalShadowCalculation_Poisson(
            P,
            N,
            dirL
        );
    }

    dirLo *= 1.0f - shadow;

    float3 pointSpotLo = float3(0.0f, 0.0f, 0.0f);

    for (uint i = 0; i < PointLightCount; ++i)
    {
        pointSpotLo += EvalPointLightPBR(
            PointLights[i],
            P,
            N,
            V,
            albedo,
            roughness,
            metalness,
            F0
        );
    }

    for (uint i = 0; i < SpotLightCount; ++i)
    {
        pointSpotLo += EvalSpotLightPBR(
            SpotLights[i],
            P,
            N,
            V,
            albedo,
            roughness,
            metalness,
            F0
        );
    }

    float3 directLighting = dirLo + pointSpotLo;

    // ------------------------------------------------------------
    // IBL / ambient
    // ------------------------------------------------------------

    float3 F = fresnelSchlickRoughness(
        max(dot(N, V), 0.0f),
        F0,
        roughness
    );

    float3 kS = F;
    float3 kD = 1.0f - kS;
    kD *= 1.0f - metalness;

    float3 irradiance = irradianceMap.Sample(
        irradianceSamplerstate,
        N
    ).rgb;

    float3 diffuse = irradiance * albedo;

    const float MAX_REFLECTION_LOD = 4.0f;

    float3 prefilteredColor = prefilterMap.SampleLevel(
        irradianceSamplerstate,
        R,
        roughness * MAX_REFLECTION_LOD
    ).rgb;

    float2 brdf = brdfLUT.Sample(
        objSamplerState,
        float2(max(dot(N, V), 0.0f), roughness)
    ).rg;

    float3 iblSpecular = prefilteredColor * (F * brdf.x + brdf.y);

    float ambientStrength = 0.005f;
    float3 ambientLighting = (kD * diffuse + iblSpecular) * ambientStrength;

    // ------------------------------------------------------------
    // Probe GI
    // ------------------------------------------------------------

    float3 color;

    if (UseGI != 0)
    {
        // Probes store incoming light; the surface reflects it tinted by its own
        // colour (diffuse only, so metals reflect none). Without the albedo multiply
        // the GI was added as untinted grey light and washed out every material.
        float3 gi = (DDGIEnabled != 0 ? DDGIGetIrradiance(P, N, normalize(CameraPos - P)) : SampleProbeGITrilinear(P, N)) * GIIntensity;
        float3 indirect = gi * albedo * (1.0f - metalness);

        color = ambientLighting + directLighting + indirect;
    }
    /*else if (UseGI != 0 && HasLightMap != 0)
    {
        float2 uv = lightUV;

        // Debug only if needed:
        // uv.y = 1.0f - uv.y;

        float3 bakedGI = Lightmap.SampleLevel(
            LightmapSampler,
            uv,
            0.0f
        ).rgb;

        // Use this if the texture is indirect lighting only:
        float3 indirect = albedo * bakedGI;

        color = ambientLighting + directLighting + indirect;
    }*/
    else
    {
        color = ambientLighting + directLighting;
    }
    if (ShowGIOnly)
    {
        // Lightmap path below is disabled, so always show the probe GI.
        // (Previously gi was left uninitialised -> black whenever HasLightMap was set.)
        // Shows the incoming light at the probes (before the surface albedo), so
        // colour bleeding shows up here as tinted light.
        float3 gi = (DDGIEnabled != 0 ? DDGIGetIrradiance(P, N, normalize(CameraPos - P)) : SampleProbeGITrilinear(P, N)) * GIIntensity;
        /*else
        {
            gi = Lightmap.Sample(LightmapSampler, lightUV).rgb;
        }*/
        return float4(gi, 1.0f);
    }

    // Tone map
    color = color / (color + float3(1.0f, 1.0f, 1.0f));

    // Gamma correct
    color = pow(color, float3(1.0f / 2.2f, 1.0f / 2.2f, 1.0f / 2.2f));

    return float4(color, 1.0f);
}
