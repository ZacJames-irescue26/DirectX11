// Software ray-traced sun shadows (optimised).
// One thread per shadow-mask pixel: read the world position/normal from the G-buffer,
// trace towards the sun through a world-space BVH, write visibility (1 = lit, 0 = shadowed).
//
// Speed-ups over the first version:
//  - Each BVH node stores BOTH children's boxes, so one 64-byte fetch tests two boxes
//    and we only descend into children the ray actually hits.
//  - Leaf children are tested straight away instead of being pushed and popped.
//  - The traversal stack lives in groupshared memory (a local array with dynamic
//    indexing gets spilled to slow scratch memory on D3D11 hardware).
//  - Nearer child first, farther child on the stack; return on the first hit.

// Compressed node (48 bytes). Child boxes = Origin + q * Scale, q = 8-bit, rounded outwards.
// Child info: 0xFFFFFFFF = none, else (count << 27) | index; count 0 = inner node.
struct BVHNode
{
    float3 Origin;
    uint   LInfo;
    float3 Scale;
    uint   RInfo;
    uint4  Q;       // L min xyz, L max xyz, R min xyz, R max xyz (8 bits each)
};

#define CHILD_NONE 0xFFFFFFFFu

struct RTTriangle
{
    float4 V0;
    float4 E1; // V1 - V0
    float4 E2; // V2 - V0
};

StructuredBuffer<BVHNode>    Nodes       : register(t0);
StructuredBuffer<RTTriangle> Tris        : register(t1);
Texture2D<float4>            PositionTex : register(t2); // world position (G-buffer)
Texture2D<float4>            NormalTex   : register(t3); // world normal (G-buffer)

Texture2D<float>             PrevMask    : register(t4); // last frame's visibility
Texture2D<float>             PrevDist    : register(t5); // last frame's distance to camera

RWTexture2D<float> ShadowMask : register(u0);
RWTexture2D<float> DistOut    : register(u1);

cbuffer RTShadowCB : register(b0)
{
    uint   Width;
    uint   Height;
    float  NormalBias;
    float  ConeAngle;       // radians, 0 = hard shadows

    float3 LightDir;        // direction the light travels
    uint   FrameIndex;

    uint   SamplesPerPixel;
    uint   NodeCount;
    float  MaxDistance;
    uint   Downscale;

    uint   DebugMode;   // 0 = shadows, 1 = traversal-cost heatmap, 2 = raw hits
    uint   MaxSteps;    // cap on node visits per ray
    float  HeatScale;
    uint   TemporalMode;

    float3 PrevCamPos;
    uint   HistoryValid;

    float3 CamPos;
    uint   Phase;       // which pixel of each 2x2 block gets traced this frame

    float4x4 PrevViewProj;

    float  TemporalAlpha;
    float  DistTolerance;
    float  CBPad1;
    float  CBPad2;
};

#define GROUP_X 8
#define GROUP_Y 8
#define GROUP_THREADS (GROUP_X * GROUP_Y)
#define STACK_SIZE 48   // near-first traversal needs at most ~depth entries (Sponza: depth 29, uses ~11)

// Strided per-thread stacks (entry * threads + thread) to avoid bank conflicts.
groupshared uint gsStack[STACK_SIZE * GROUP_THREADS];

// Slab test returning the entry distance. invDir keeps the ray's sign.
bool RayBox(float3 origin, float3 invDir, float3 bmin, float3 bmax, float tMax, out float tEnter)
{
    float3 t0 = (bmin - origin) * invDir;
    float3 t1 = (bmax - origin) * invDir;
    float3 tNear = min(t0, t1);
    float3 tFar = max(t0, t1);
    tEnter = max(max(tNear.x, tNear.y), max(tNear.z, 0.0f));
    float tExit = min(min(tFar.x, tFar.y), min(tFar.z, tMax));
    return tEnter <= tExit;
}

// Moller-Trumbore using precomputed edges. Both faces count.
bool RayTriangle(float3 origin, float3 dir, RTTriangle tri, float tMax)
{
    float3 p = cross(dir, tri.E2.xyz);
    float det = dot(tri.E1.xyz, p);
    float invDet = 1.0f / det;

    float3 s = origin - tri.V0.xyz;
    float u = dot(s, p) * invDet;
    float3 q = cross(s, tri.E1.xyz);
    float v = dot(dir, q) * invDet;
    float t = dot(tri.E2.xyz, q) * invDet;

    // Single combined test (fewer branches than early-outs on GPUs).
    return abs(det) > 1e-10f && u >= 0.0f && v >= 0.0f && u + v <= 1.0f && t > 1e-4f && t < tMax;
}

bool LeafHit(uint first, uint count, float3 origin, float3 dir, float tMax)
{
    [loop]
    for (uint i = 0; i < count; ++i)
    {
        if (RayTriangle(origin, dir, Tris[first + i], tMax))
            return true;
    }
    return false;
}

// Shadow rays only need "is anything in the way?", so return on the first hit.
bool AnyHit(float3 origin, float3 dir, float tMax, uint tid, inout uint steps)
{
    if (NodeCount == 0)
        return false;

    float3 safeDir = float3(
        abs(dir.x) > 1e-8f ? dir.x : (dir.x >= 0.0f ? 1e-8f : -1e-8f),
        abs(dir.y) > 1e-8f ? dir.y : (dir.y >= 0.0f ? 1e-8f : -1e-8f),
        abs(dir.z) > 1e-8f ? dir.z : (dir.z >= 0.0f ? 1e-8f : -1e-8f));
    float3 invDir = 1.0f / safeDir;

    uint sp = 0;
    uint nodeIndex = 0;

    [loop]
    for (;;)
    {
        // Safety cap: a pathological ray (very dense / overlapping geometry) gives up
        // and counts as lit instead of stalling the whole frame.
        if (++steps > MaxSteps)
            return false;

        BVHNode n = Nodes[nodeIndex];

        // Decode the two 8-bit child boxes.
        float3 lmin = n.Origin + float3(n.Q.x & 255u, (n.Q.x >> 8) & 255u, (n.Q.x >> 16) & 255u) * n.Scale;
        float3 lmax = n.Origin + float3(n.Q.x >> 24, n.Q.y & 255u, (n.Q.y >> 8) & 255u) * n.Scale;
        float3 rmin = n.Origin + float3((n.Q.y >> 16) & 255u, n.Q.y >> 24, n.Q.z & 255u) * n.Scale;
        float3 rmax = n.Origin + float3((n.Q.z >> 8) & 255u, (n.Q.z >> 16) & 255u, n.Q.z >> 24) * n.Scale;

        uint lIndex = n.LInfo & 0x07FFFFFFu, lCount = n.LInfo >> 27;
        uint rIndex = n.RInfo & 0x07FFFFFFu, rCount = n.RInfo >> 27;

        float tl, tr;
        bool hitL = RayBox(origin, invDir, lmin, lmax, tMax, tl) && (n.LInfo != CHILD_NONE);
        bool hitR = RayBox(origin, invDir, rmin, rmax, tMax, tr) && (n.RInfo != CHILD_NONE);

        // Leaf children: test their triangles right away.
        if (hitL && lCount > 0)
        {
            if (LeafHit(lIndex, lCount, origin, dir, tMax))
                return true;
            hitL = false;
        }
        if (hitR && rCount > 0)
        {
            if (LeafHit(rIndex, rCount, origin, dir, tMax))
                return true;
            hitR = false;
        }

        if (hitL && hitR)
        {
            // Visit the nearer child next, keep the farther one for later.
            bool leftFirst = tl <= tr;
            uint nearIdx = leftFirst ? lIndex : rIndex;
            uint farIdx = leftFirst ? rIndex : lIndex;
            if (sp < STACK_SIZE)
            {
                gsStack[sp * GROUP_THREADS + tid] = farIdx;
                sp++;
            }
            nodeIndex = nearIdx;
        }
        else if (hitL)
        {
            nodeIndex = lIndex;
        }
        else if (hitR)
        {
            nodeIndex = rIndex;
        }
        else
        {
            if (sp == 0)
                break;
            sp--;
            nodeIndex = gsStack[sp * GROUP_THREADS + tid];
        }
    }
    return false;
}

uint PCGHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float Rand(inout uint seed)
{
    seed = PCGHash(seed);
    return (seed & 0x00FFFFFFu) / 16777216.0f;
}

// Random direction inside a cone of half-angle `angle` around L (soft sun shadows).
float3 SampleCone(float3 L, float angle, inout uint seed)
{
    float3 up = abs(L.y) < 0.999f ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 T = normalize(cross(up, L));
    float3 B = cross(L, T);

    float r = sqrt(Rand(seed)) * tan(angle);
    float phi = 6.28318530718f * Rand(seed);
    return normalize(L + (T * cos(phi) + B * sin(phi)) * r);
}

// Try to fetch last frame's visibility for world point P. Fails when the point was
// off-screen last frame, or when the surface there last frame was at a different
// distance (it was hidden behind something, or something moved in front).
bool FetchHistory(float3 P, out float history)
{
    history = 0.0f;
    if (TemporalMode == 0 || HistoryValid == 0)
        return false;

    float4 clip = mul(float4(P, 1.0f), PrevViewProj);
    if (clip.w <= 1e-5f)
        return false;

    float2 ndc = clip.xy / clip.w;
    float2 uv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
    if (any(uv < 0.0f) || any(uv > 1.0f))
        return false;

    int2 hp = clamp(int2(uv * float2(Width, Height)), int2(0, 0), int2(Width, Height) - 1);
    float prevDist = PrevDist.Load(int3(hp, 0));
    float expected = length(P - PrevCamPos);
    if (prevDist <= 0.0f || abs(prevDist - expected) > DistTolerance * expected + 1e-3f)
        return false;

    history = PrevMask.Load(int3(hp, 0));
    return true;
}

[numthreads(GROUP_X, GROUP_Y, 1)]
void main(uint3 id : SV_DispatchThreadID, uint tid : SV_GroupIndex)
{
    if (id.x >= Width || id.y >= Height)
        return;

    int2 src = int2(id.xy * max(Downscale, 1u));
    float3 P = PositionTex.Load(int3(src, 0)).xyz;

    // Sky: the G-buffer position is cleared to 0 (same test the lighting shader uses).
    if (all(P == 0.0f))
    {
        ShadowMask[id.xy] = 1.0f;
        DistOut[id.xy] = 0.0f; // never reused
        return;
    }

    DistOut[id.xy] = length(P - CamPos);

    float3 N = normalize(NormalTex.Load(int3(src, 0)).xyz);
    float3 L = normalize(-LightDir);

    // Facing away from the sun: no direct light anyway, skip the ray.
    // (Debug view 2 traces anyway, so black there always means a real hit.)
    if (dot(N, L) <= 0.0f && DebugMode != 2)
    {
        ShadowMask[id.xy] = 0.0f;
        return;
    }

    // ---- Temporal reuse: each frame only one pixel of every 2x2 block is traced;
    //      the other three reuse last frame's answer if it is still valid. ----
    float history;
    bool haveHistory = FetchHistory(P, history);
    uint myCode = (id.x & 1u) | ((id.y & 1u) << 1);
    bool traceNow = !haveHistory || myCode == Phase || DebugMode != 0;

    if (!traceNow)
    {
        ShadowMask[id.xy] = history;
        return;
    }

    // Offset along the normal (and a little towards the light) to avoid self-hits.
    float3 origin = P + N * NormalBias + L * (NormalBias * 0.5f);

    uint samples = (ConeAngle > 0.0f) ? max(SamplesPerPixel, 1u) : 1u;
    uint seed = PCGHash(id.x + id.y * 65536u) ^ PCGHash(FrameIndex);

    float visible = 0.0f;
    uint steps = 0;
    [loop]
    for (uint s = 0; s < samples; ++s)
    {
        float3 dir = (ConeAngle > 0.0f) ? SampleCone(L, ConeAngle, seed) : L;
        if (!AnyHit(origin, dir, MaxDistance, tid, steps))
            visible += 1.0f;
    }
    visible /= samples;

    // Soft shadows are noisy per frame: blend with history to average them out.
    // Hard shadows are exact every frame, so no blending (no ghosting).
    if (haveHistory && ConeAngle > 0.0f)
        visible = lerp(history, visible, TemporalAlpha);

    if (DebugMode == 1)
        ShadowMask[id.xy] = steps / max(HeatScale, 1.0f); // 1.0 = HeatScale node visits
    else
        ShadowMask[id.xy] = visible;
}
