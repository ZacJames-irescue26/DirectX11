#include "../../include/GPUSurfel.hlsli"
#include "../../include/GPUProbe.hlsli"

// Pass 2: one thread group per probe. Each probe only walks the bricks it
// references (bricks that hold surfels this probe saw in its own capture),
// then writes its ambient cube directly. No atomics / normalize pass needed.

struct SurfelBrick
{
    uint SurfelOffset;
    uint SurfelCount;
};

StructuredBuffer<GPUSurfel>   Surfels         : register(t0); // sorted by brick
StructuredBuffer<float4>      SurfelRadiance  : register(t1); // from SurfelDirectLighting_c
StructuredBuffer<uint2>       ProbeBrickRange : register(t2); // x = offset into list, y = count
StructuredBuffer<uint>        ProbeBrickList  : register(t3);
StructuredBuffer<SurfelBrick> Bricks          : register(t4);

RWStructuredBuffer<GPUProbe> Probes : register(u0);

cbuffer GatherCB : register(b0)
{
    uint  ProbeCount;
    float InfluenceRadius;
    float MaxSurfelArea;
    float GatherPad;
};

#define GROUP_SIZE 64

groupshared float3 gsCube[GROUP_SIZE * 6];

[numthreads(GROUP_SIZE, 1, 1)]
void main(uint3 gid : SV_GroupID, uint t : SV_GroupIndex)
{
    uint probeIndex = gid.x;
    if (probeIndex >= ProbeCount)
        return; // whole group exits together, so no barrier problems

    float3 P = Probes[probeIndex].Position;

    float radius = max(InfluenceRadius, 0.001f);
    float radius2 = radius * radius;

    float3 c0 = 0, c1 = 0, c2 = 0, c3 = 0, c4 = 0, c5 = 0;

    uint2 range = ProbeBrickRange[probeIndex];

    for (uint b = 0; b < range.y; ++b)
    {
        SurfelBrick brick = Bricks[ProbeBrickList[range.x + b]];

        for (uint i = t; i < brick.SurfelCount; i += GROUP_SIZE)
        {
            uint si = brick.SurfelOffset + i;
            GPUSurfel s = Surfels[si];

            float3 radiance = SurfelRadiance[si].rgb;
            if (all(radiance <= 0.0f))
                continue;

            float3 toProbe = P - s.Position;
            float dist2 = dot(toProbe, toProbe);
            if (dist2 > radius2)
                continue;

            float dist = sqrt(max(dist2, 0.0001f));
            float3 dirToProbe = toProbe / dist;

            // Surfel emits along its normal.
            float facing = saturate(dot(normalize(s.Normal), dirToProbe));
            if (facing <= 0.0f)
                continue;

            float falloff = saturate(1.0f - dist / radius);
            float weight = facing * falloff * falloff / max(dist2, 0.25f);

            float area = clamp(s.Area, 0.0001f, MaxSurfelArea);
            float3 contribution = radiance * area * weight;

            // Direction (from the probe) that this light arrives from.
            float3 dir = -dirToProbe;
            float3 d2 = dir * dir;

            if (dir.x > 0.0f) c0 += contribution * d2.x; else c1 += contribution * d2.x;
            if (dir.y > 0.0f) c2 += contribution * d2.y; else c3 += contribution * d2.y;
            if (dir.z > 0.0f) c4 += contribution * d2.z; else c5 += contribution * d2.z;
        }
    }

    gsCube[t * 6 + 0] = c0;
    gsCube[t * 6 + 1] = c1;
    gsCube[t * 6 + 2] = c2;
    gsCube[t * 6 + 3] = c3;
    gsCube[t * 6 + 4] = c4;
    gsCube[t * 6 + 5] = c5;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = GROUP_SIZE / 2; stride > 0; stride >>= 1)
    {
        if (t < stride)
        {
            [unroll]
            for (uint f = 0; f < 6; ++f)
                gsCube[t * 6 + f] += gsCube[(t + stride) * 6 + f];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (t == 0)
    {
        GPUProbe p = Probes[probeIndex];
        p.AmbientCube0 = gsCube[0];
        p.AmbientCube1 = gsCube[1];
        p.AmbientCube2 = gsCube[2];
        p.AmbientCube3 = gsCube[3];
        p.AmbientCube4 = gsCube[4];
        p.AmbientCube5 = gsCube[5];
        Probes[probeIndex] = p;
    }
}
