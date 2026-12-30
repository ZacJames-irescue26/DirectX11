// DDGI step 1: every probe traces DDGIRaysPerProbe rays (one thread per ray) and
// shades what they hit. Output per ray: float4(radiance, hit distance).
// Distance < 0 marks a back-face hit (the probe is probably inside geometry).

#define BVH_NODES_REGISTER t0
#define BVH_TRIS_REGISTER t1
#define BVH_GROUP_THREADS 64
#include "../include/BVHTraversal.hlsli"

#define DDGI_CB_REGISTER b1
#define DDGI_IRRADIANCE_REGISTER t3
#define DDGI_DISTANCE_REGISTER t4
#define DDGI_SAMPLER_REGISTER s0
#include "../include/DDGICommon.hlsli"

StructuredBuffer<float4>   TriAlbedo : register(t2);
RWStructuredBuffer<float4> RayData   : register(u0);

static const float PI = 3.14159265f;

[numthreads(BVH_GROUP_THREADS, 1, 1)]
void main(uint3 gid : SV_GroupID, uint tid : SV_GroupIndex)
{
    uint rayIndex = gid.x * BVH_GROUP_THREADS + tid;
    uint probeIndex = gid.y;
    if (rayIndex >= DDGIRaysPerProbe || probeIndex >= DDGIProbeCount())
        return;

    float3 origin = DDGIProbePosition(DDGIProbeCoords(probeIndex));
    float3 dir = DDGIRayDirection(rayIndex);

    float t;
    uint tri;
    float4 result;

    if (!BVHClosestHit(origin, dir, DDGIMaxRayDistance, tid, DDGIMaxSteps, t, tri))
    {
        // Miss: sky.
        result = float4(DDGISkyColor, 1e27f);
    }
    else
    {
        RTTriangle T = BVHTris[tri];
        float3 n = normalize(cross(T.E1.xyz, T.E2.xyz));

        if (dot(n, dir) > 0.0f)
        {
            // Back face: the ray started behind this surface. No light, and store a
            // shortened negative distance so the probe's visibility treats it as blocked.
            result = float4(0.0f, 0.0f, 0.0f, -0.2f * t);
        }
        else
        {
            float3 hitP = origin + dir * t;
            float3 albedo = TriAlbedo[tri].rgb;

            // Direct sun at the hit point (shadow ray through the same BVH).
            float3 L = normalize(-DDGISunDir);
            float NoL = dot(n, L);
            float3 E = 0.0f;
            if (NoL > 0.0f)
            {
                float3 so = hitP + n * 0.02f * DDGISpacing;
                if (!BVHAnyHit(so, L, DDGIMaxRayDistance, tid, DDGIMaxSteps))
                    E = DDGISunRadiance * NoL;
            }

            // Lambert: outgoing radiance = albedo / pi * irradiance.
            float3 radiance = albedo / PI * E;

            // Multi-bounce: light already in the probes at the hit point (stored as E / pi).
            if (DDGIHistoryValid != 0)
                radiance += albedo * DDGIGetIrradiance(hitP, n, -dir) * DDGIBounceScale;

            result = float4(radiance, t);
        }
    }

    RayData[probeIndex * DDGIRaysPerProbe + rayIndex] = result;
}
