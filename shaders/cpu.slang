// Stand-ins for what C++ has no equivalent of, used when the path tracer is compiled for the processor.
// The functions named cpu... are written in src/cpu/Prelude.h and call Embree in the host program.

void cpuTrace(float3 o, float3 d, float3 range, uint mask, uint flags, uint4 last, out float4 a, out uint4 b)
{
    __target_switch
    {
    case cpp: __intrinsic_asm "cpuTrace($0, $1, $2, $3, $4, $5, $6, $7)";
    }
}

// Adds one and returns the number before.
void cpuCount(RWStructuredBuffer<uint> b, uint i, out uint prev)
{
    __target_switch
    {
    case cpp: __intrinsic_asm "cpuCount($0, $1, $2)";
    }
}

static const uint CPU_ANY_OPAQUE = 1, CPU_ALL_CANDIDATES = 2, CPU_SKIP_BOXES = 4;

// Finds candidates from near to far, so the first one that is kept is the closest.
struct CpuQuery<let FLAGS : uint>
{
    float3 o, d;
    float t0, t1, first;
    uint mask, flags;
    uint4 last;                 // Instance, geometry, primitive and kind of the candidate: 0 none, 1 opaque and
    float4 hit;                 // 2 other triangle, 3 opaque and 4 other box. hit: distance and barycentrics.
    bool done, committed;
    float committedT;

    [mutating] void TraceRayInline(RaytracingAccelerationStructure scene, uint f, uint m, RayDesc r)
    {
        o = r.Origin; d = r.Direction; t0 = first = r.TMin; t1 = r.TMax;
        f |= FLAGS;
        mask = m;
        flags = ((f & RAY_FLAG_FORCE_NON_OPAQUE) != 0 ? CPU_ALL_CANDIDATES : 0) | ((f & RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH) != 0 ? CPU_ANY_OPAQUE : 0) | ((f & RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES) != 0 ? CPU_SKIP_BOXES : 0);
        last = uint4(NONE, NONE, NONE, 0);
        done = committed = false;
        committedT = t1;
        hit = 0;
    }
    [mutating] bool Proceed()
    {
        if (done || committed) return false;
        uint4 before = last;
        cpuTrace(o, d, float3(t0, t1, first), mask, flags, before, hit, last);
        if (last.w == 0) { done = true; return false; }
        t0 = hit.x;
        if (last.w == 1) { committed = true; committedT = hit.x; return false; }
        return true;
    }
    uint CandidateType() { return last.w >= 3 ? 1 : 0; }
    uint CandidateInstanceID() { return last.x; }
    uint CandidateGeometryIndex() { return last.y; }
    uint CandidatePrimitiveIndex() { return last.z; }
    float CandidateTriangleRayT() { return hit.x; }
    float2 CandidateTriangleBarycentrics() { return hit.yz; }
    bool CandidateProceduralPrimitiveNonOpaque() { return last.w == 4; }
    float3 CandidateObjectRayOrigin()
    {
        uint i = gInstances[last.x].obj;
        if (i == NONE) return o;
        Object x = gObjects[i];
        return float3(dot(x.toObject[0], float4(o, 1)), dot(x.toObject[1], float4(o, 1)), dot(x.toObject[2], float4(o, 1)));
    }
    float3 CandidateObjectRayDirection()
    {
        uint i = gInstances[last.x].obj;
        if (i == NONE) return d;
        Object x = gObjects[i];
        return float3(dot(x.toObject[0].xyz, d), dot(x.toObject[1].xyz, d), dot(x.toObject[2].xyz, d));
    }
    [mutating] void CommitNonOpaqueTriangleHit() { committed = true; committedT = hit.x; }
    [mutating] void CommitProceduralPrimitiveHit(float t) { committed = true; committedT = t; }
    uint CommittedStatus() { return committed ? (last.w >= 3 ? 2 : 1) : 0; }
    float CommittedRayT() { return committedT; }
    uint CommittedInstanceID() { return last.x; }
    uint CommittedGeometryIndex() { return last.y; }
    uint CommittedPrimitiveIndex() { return last.z; }
    float2 CommittedTriangleBarycentrics() { return hit.yz; }
    float3 CommittedObjectRayOrigin() { return CandidateObjectRayOrigin(); }
    float3 CommittedObjectRayDirection() { return CandidateObjectRayDirection(); }
}
#define RayQuery CpuQuery
