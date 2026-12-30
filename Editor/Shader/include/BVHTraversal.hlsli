#ifndef BVH_TRAVERSAL_HLSLI
#define BVH_TRAVERSAL_HLSLI

// Shared software ray tracing against the BVH built by RayTracedShadowPass.
//
// Before including, define (defaults shown):
//   BVH_NODES_REGISTER   t0     compressed nodes
//   BVH_TRIS_REGISTER    t1     triangles (v0 + two edges)
//   BVH_GROUP_THREADS    64     threads per group (sizes the groupshared stack)
//   BVH_STACK_SIZE       48
// and call the functions with SV_GroupIndex as `tid`.

#ifndef BVH_NODES_REGISTER
#define BVH_NODES_REGISTER t0
#endif
#ifndef BVH_TRIS_REGISTER
#define BVH_TRIS_REGISTER t1
#endif
#ifndef BVH_GROUP_THREADS
#define BVH_GROUP_THREADS 64
#endif
#ifndef BVH_STACK_SIZE
#define BVH_STACK_SIZE 48
#endif

// Compressed node (48 bytes): child boxes = Origin + q * Scale, q 8-bit, rounded outwards.
// Child info: 0xFFFFFFFF = none, else (count << 27) | index; count 0 = inner node.
struct BVHNode
{
    float3 Origin;
    uint   LInfo;
    float3 Scale;
    uint   RInfo;
    uint4  Q;
};

struct RTTriangle
{
    float4 V0;
    float4 E1;
    float4 E2;
};

#define BVH_CHILD_NONE 0xFFFFFFFFu

StructuredBuffer<BVHNode>    BVHNodes : register(BVH_NODES_REGISTER);
StructuredBuffer<RTTriangle> BVHTris  : register(BVH_TRIS_REGISTER);

groupshared uint gsBVHStack[BVH_STACK_SIZE * BVH_GROUP_THREADS];

float3 BVHSafeInvDir(float3 dir)
{
    float3 safeDir = float3(
        abs(dir.x) > 1e-8f ? dir.x : (dir.x >= 0.0f ? 1e-8f : -1e-8f),
        abs(dir.y) > 1e-8f ? dir.y : (dir.y >= 0.0f ? 1e-8f : -1e-8f),
        abs(dir.z) > 1e-8f ? dir.z : (dir.z >= 0.0f ? 1e-8f : -1e-8f));
    return 1.0f / safeDir;
}

bool BVHRayBox(float3 origin, float3 invDir, float3 bmin, float3 bmax, float tMax, out float tEnter)
{
    float3 t0 = (bmin - origin) * invDir;
    float3 t1 = (bmax - origin) * invDir;
    float3 tNear = min(t0, t1);
    float3 tFar = max(t0, t1);
    tEnter = max(max(tNear.x, tNear.y), max(tNear.z, 0.0f));
    float tExit = min(min(tFar.x, tFar.y), min(tFar.z, tMax));
    return tEnter <= tExit;
}

// Moller-Trumbore, both faces. Returns hit distance in t.
bool BVHRayTriangle(float3 origin, float3 dir, RTTriangle tri, float tMax, out float t)
{
    float3 p = cross(dir, tri.E2.xyz);
    float det = dot(tri.E1.xyz, p);
    float invDet = 1.0f / det;

    float3 s = origin - tri.V0.xyz;
    float u = dot(s, p) * invDet;
    float3 q = cross(s, tri.E1.xyz);
    float v = dot(dir, q) * invDet;
    t = dot(tri.E2.xyz, q) * invDet;

    return abs(det) > 1e-10f && u >= 0.0f && v >= 0.0f && u + v <= 1.0f && t > 1e-4f && t < tMax;
}

void BVHDecodeNode(BVHNode n, out float3 lmin, out float3 lmax, out float3 rmin, out float3 rmax)
{
    lmin = n.Origin + float3(n.Q.x & 255u, (n.Q.x >> 8) & 255u, (n.Q.x >> 16) & 255u) * n.Scale;
    lmax = n.Origin + float3(n.Q.x >> 24, n.Q.y & 255u, (n.Q.y >> 8) & 255u) * n.Scale;
    rmin = n.Origin + float3((n.Q.y >> 16) & 255u, n.Q.y >> 24, n.Q.z & 255u) * n.Scale;
    rmax = n.Origin + float3((n.Q.z >> 8) & 255u, (n.Q.z >> 16) & 255u, n.Q.z >> 24) * n.Scale;
}

// Any hit (shadow rays). maxSteps caps pathological rays (they count as a miss).
bool BVHAnyHit(float3 origin, float3 dir, float tMax, uint tid, uint maxSteps)
{
    float3 invDir = BVHSafeInvDir(dir);
    uint sp = 0;
    uint nodeIndex = 0;
    uint steps = 0;

    [loop]
    for (;;)
    {
        if (++steps > maxSteps)
            return false;

        BVHNode n = BVHNodes[nodeIndex];
        float3 lmin, lmax, rmin, rmax;
        BVHDecodeNode(n, lmin, lmax, rmin, rmax);
        uint lIndex = n.LInfo & 0x07FFFFFFu, lCount = n.LInfo >> 27;
        uint rIndex = n.RInfo & 0x07FFFFFFu, rCount = n.RInfo >> 27;

        float tl, tr;
        bool hitL = BVHRayBox(origin, invDir, lmin, lmax, tMax, tl) && (n.LInfo != BVH_CHILD_NONE);
        bool hitR = BVHRayBox(origin, invDir, rmin, rmax, tMax, tr) && (n.RInfo != BVH_CHILD_NONE);

        if (hitL && lCount > 0)
        {
            [loop] for (uint i = 0; i < lCount; ++i)
            {
                float t;
                if (BVHRayTriangle(origin, dir, BVHTris[lIndex + i], tMax, t))
                    return true;
            }
            hitL = false;
        }
        if (hitR && rCount > 0)
        {
            [loop] for (uint i = 0; i < rCount; ++i)
            {
                float t;
                if (BVHRayTriangle(origin, dir, BVHTris[rIndex + i], tMax, t))
                    return true;
            }
            hitR = false;
        }

        if (hitL && hitR)
        {
            bool leftFirst = tl <= tr;
            if (sp < BVH_STACK_SIZE)
            {
                gsBVHStack[sp * BVH_GROUP_THREADS + tid] = leftFirst ? rIndex : lIndex;
                sp++;
            }
            nodeIndex = leftFirst ? lIndex : rIndex;
        }
        else if (hitL) nodeIndex = lIndex;
        else if (hitR) nodeIndex = rIndex;
        else
        {
            if (sp == 0) break;
            sp--;
            nodeIndex = gsBVHStack[sp * BVH_GROUP_THREADS + tid];
        }
    }
    return false;
}

// Closest hit (GI rays). Returns the nearest triangle (index into BVHTris) and its distance.
bool BVHClosestHit(float3 origin, float3 dir, float tMax, uint tid, uint maxSteps, out float tHit, out uint triIndex)
{
    float3 invDir = BVHSafeInvDir(dir);
    tHit = tMax;
    triIndex = 0xFFFFFFFFu;
    uint sp = 0;
    uint nodeIndex = 0;
    uint steps = 0;

    [loop]
    for (;;)
    {
        if (++steps > maxSteps)
            break;

        BVHNode n = BVHNodes[nodeIndex];
        float3 lmin, lmax, rmin, rmax;
        BVHDecodeNode(n, lmin, lmax, rmin, rmax);
        uint lIndex = n.LInfo & 0x07FFFFFFu, lCount = n.LInfo >> 27;
        uint rIndex = n.RInfo & 0x07FFFFFFu, rCount = n.RInfo >> 27;

        // Boxes are tested against the closest hit so far, so far-away subtrees are skipped.
        float tl, tr;
        bool hitL = BVHRayBox(origin, invDir, lmin, lmax, tHit, tl) && (n.LInfo != BVH_CHILD_NONE);
        bool hitR = BVHRayBox(origin, invDir, rmin, rmax, tHit, tr) && (n.RInfo != BVH_CHILD_NONE);

        if (hitL && lCount > 0)
        {
            [loop] for (uint i = 0; i < lCount; ++i)
            {
                float t;
                if (BVHRayTriangle(origin, dir, BVHTris[lIndex + i], tHit, t))
                {
                    tHit = t;
                    triIndex = lIndex + i;
                }
            }
            hitL = false;
        }
        if (hitR && rCount > 0)
        {
            [loop] for (uint i = 0; i < rCount; ++i)
            {
                float t;
                if (BVHRayTriangle(origin, dir, BVHTris[rIndex + i], tHit, t))
                {
                    tHit = t;
                    triIndex = rIndex + i;
                }
            }
            hitR = false;
        }

        if (hitL && hitR)
        {
            bool leftFirst = tl <= tr;
            if (sp < BVH_STACK_SIZE)
            {
                gsBVHStack[sp * BVH_GROUP_THREADS + tid] = leftFirst ? rIndex : lIndex;
                sp++;
            }
            nodeIndex = leftFirst ? lIndex : rIndex;
        }
        else if (hitL) nodeIndex = lIndex;
        else if (hitR) nodeIndex = rIndex;
        else
        {
            if (sp == 0) break;
            sp--;
            nodeIndex = gsBVHStack[sp * BVH_GROUP_THREADS + tid];
        }
    }
    return triIndex != 0xFFFFFFFFu;
}

#endif
