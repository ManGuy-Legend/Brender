// Ray traversal, light sampling and volume tracking.

struct Hit { float t; uint tri; uint obj; float2 bary; }

uint instanceObj(uint inst, uint tri)
{
#if HAS_INSTANCES
    uint o = gInstances[inst].obj;
    if (o != NONE) return o;
#endif
    return gTris[tri].obj;
}
uint triIndex(uint inst, uint geom, uint prim)
{
#if !HAS_INSTANCES
    inst = 0;
#endif
    Instance i = gInstances[inst];
    return (geom == 0 ? i.base0 : i.base1) + prim;
}

float3 toWorldPoint(uint obj, float3 p)
{
    Object o = gObjects[obj];
    return float3(dot(o.toWorld[0], float4(p, 1)), dot(o.toWorld[1], float4(p, 1)), dot(o.toWorld[2], float4(p, 1)));
}
float3 toWorldNormal(uint obj, float3 n)
{
    Object o = gObjects[obj];
    return normalize(o.toObject[0].xyz * n.x + o.toObject[1].xyz * n.y + o.toObject[2].xyz * n.z);
}
float3 toWorldDir(uint obj, float3 v)
{
    Object o = gObjects[obj];
    return float3(dot(o.toWorld[0].xyz, v), dot(o.toWorld[1].xyz, v), dot(o.toWorld[2].xyz, v));
}

// Is the triangle stored in object space?
bool instanced(uint tri)
{
#if HAS_INSTANCES
    return (gTris[tri].mat & PRIM_LOCAL) != 0;
#else
    return false;
#endif
}

#define HAS_BOXES (HAS_POINTS || HAS_CURVES)
#if HAS_BOXES
// Sphere hits store their normal as octahedral coordinates.
float2 octWrite(float3 n)
{
    float2 e = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    return n.z < 0 ? (1 - abs(e.yx)) * select(e >= 0, float2(1), float2(-1)) : e;
}
float3 octRead(float2 e)
{
    float3 v = float3(e, 1 - abs(e.x) - abs(e.y));
    float t = max(-v.z, 0);
    v.x += v.x >= 0 ? -t : t;
    v.y += v.y >= 0 ? -t : t;
    return normalize(v);
}
// point_intersect_test() of Cycles.
bool hitSphere(Tri s, float3 o, float3 d, float tmin, float tmax, out float t, out float2 normal)
{
    t = 0; normal = 0;
    float3 c = s.p0 - o;
    float r = s.e1.x, k = 1 / dot(d, d), m = dot(c, d) * k;
    float3 perp = c - m * d;
    float l2 = dot(perp, perp);
    if (!(l2 <= r * r)) return false;
    float x = sqrt((r * r - l2) * k);
    bool front = m - x >= tmin && m - x <= tmax, back = m + x >= tmin && m + x <= tmax;
    if (!front && !back) return false;
    t = front ? m - x : m + x;
    normal = octWrite(normalize((front ? -x : x) * d - perp));
    return true;
}

// A cone with round ends, seen from outside only. b: position along the axis and angle around it.
bool hitCurve(Tri s, float3 o, float3 d, float tmin, float tmax, out float t, out float2 b)
{
    t = 0; b = 0;
    float dl = length(d);
    float3 n = d / dl, ba = s.e1;
    // Start close to the curve, which keeps thin ones precise.
    float shift = dot(s.p0 + ba * 0.5 - o, n);
    float3 oa = o + n * shift - s.p0, ob = oa - ba;
    float ra = s.e2.x, rb = s.e2.y, rr = ra - rb;
    float m0 = dot(ba, ba), m1 = dot(ba, oa), m2 = dot(ba, n), m3 = dot(n, oa), m5 = dot(oa, oa), m6 = dot(ob, n), m7 = dot(ob, ob);
    float d2 = m0 - rr * rr, x = 1e30;
    float k2 = d2 - m2 * m2, k1 = d2 * m3 - m1 * m2 + m2 * rr * ra, k0 = d2 * m5 - m1 * m1 + m1 * rr * ra * 2 - m0 * ra * ra;
    float h = k1 * k1 - k0 * k2;
    if (h < 0 || d2 <= 0) {
        if (d2 > 0) return false;
    } else if (abs(k2) > 1e-20) {
        float y = (-sqrt(h) - k1) / k2, z = m1 - ra * rr + y * m2;
        if (z > 0 && z < d2) x = y;
    }
    if (x > 1e29) {
        float h1 = m3 * m3 - m5 + ra * ra, h2 = m6 * m6 - m7 + rb * rb;
        if (h1 > 0) x = -m3 - sqrt(h1);
        if (h2 > 0) x = min(x, -m6 - sqrt(h2));
    }
    if (x > 1e29) return false;
    t = (x + shift) / dl;
    if (!(t >= tmin && t <= tmax)) return false;
    float3 p = oa + n * x;
    float u = m0 > 0 ? saturate(dot(p, ba) / m0) : 0;
    float3 X, Y;
    basis(m0 > 0 ? ba / sqrt(m0) : n, X, Y);
    b = float2(u, atan2(dot(p, Y), dot(p, X)));
    return true;
}

bool hitBox(uint tri, float3 o, float3 d, float tmin, float tmax, out float t, out float2 b)
{
    Tri s = gTris[tri];
#if HAS_CURVES
#if HAS_POINTS
    if ((s.mat & PRIM_CURVE) != 0)
#endif
    return hitCurve(s, o, d, tmin, tmax, t, b);
#endif
#if HAS_POINTS
    return hitSphere(s, o, d, tmin, tmax, t, b);
#endif
}
#endif

// Fills a shading context. The hit position comes from the triangle, not from the ray.
Ctx surfaceContext(Tri t, uint tri, uint obj, float2 b, float3 dir)
{
    Ctx c = {};
#if HAS_BOXES
    if ((t.mat & (PRIM_SPHERE | PRIM_CURVE)) != 0) {
        float3 n;
        if ((t.mat & PRIM_SPHERE) != 0) {
            n = octRead(b);
            c.P = t.p0 + n * t.e1.x;
            c.radius = t.e1.x;
        } else {
            float3 X, Y;
            float l = length(t.e1), s, k;
            basis(l > 0 ? t.e1 / l : float3(0, 0, 1), X, Y);
            sincos(b.y, s, k);
            c.radius = lerp(t.e2.x, t.e2.y, b.x);
            n = X * k + Y * s;
            c.P = t.p0 + t.e1 * b.x + n * c.radius;
            // The normal of a cone leans towards the thin end.
            n = normalize(n + (l > 0 ? t.e1 * ((t.e2.x - t.e2.y) / (l * l)) : float3(0)));
            c.uv = t.uv0;
            c.bary = float2(b.x, 0);
        }
#if HAS_INSTANCES
        if ((t.mat & PRIM_LOCAL) != 0) {
            c.radius *= length(toWorldDir(obj, n));
            c.P = toWorldPoint(obj, c.P);
            n = toWorldNormal(obj, n);
        }
#endif
        c.I = -dir;
        c.backfacing = dot(n, dir) > 0;
        c.Ng = c.N = c.backfacing ? -n : n;
        c.tri = tri; c.obj = obj; c.vol = NONE;
        return c;
    }
#endif
    float w = 1 - b.x - b.y;
    float3 P = t.p0 + b.x * t.e1 + b.y * t.e2;
    float3 Ng = cross(t.e1, t.e2);
    float3 N;
    bool smooth = (t.mat & PRIM_SMOOTH) != 0;
    if (smooth) N = octDecode(t.n0) * w + octDecode(t.n1) * b.x + octDecode(t.n2) * b.y;
#if HAS_INSTANCES
    if ((t.mat & PRIM_LOCAL) != 0) {
        P = toWorldPoint(obj, P);
        Ng = toWorldNormal(obj, Ng);
        if (smooth) N = toWorldNormal(obj, N);
    }
#endif
    Ng = normalize(Ng);
    N = smooth ? normalize(N) : Ng;
    if (smooth && any(isnan(N))) N = Ng;
    c.P = P;
    c.I = -dir;
    c.backfacing = dot(Ng, dir) > 0;
    c.Ng = c.backfacing ? -Ng : Ng;
    c.N = c.backfacing ? -N : N;
    c.uv = t.uv0 * w + t.uv1 * b.x + t.uv2 * b.y;
    c.tri = tri;
    c.obj = obj;
    c.bary = b;
    c.vol = NONE;
    return c;
}

float4 triOpacity(uint tri, uint inst, float2 bary, float3 dir, uint ray, float t, inout uint h)
{
    Tri r = gTris[tri];
    Ctx c = surfaceContext(r, tri, instanceObj(inst, tri), bary, dir);
    c.ray = ray;
    c.rayLength = t;
    return evalOpacity(r.mat & 0xffff, c, h);
}

// While the light on shadow catchers without the other objects is traced, only they are visible.
static bool gCatcherOnly;
uint rayMask(uint ray)
{
#if HAS_SHADOW_CATCHER
    if (gCatcherOnly) return 64;
#endif
    return ray;
}

// Light linking: is the set part of a collection of sets?
bool linked(uint2 sets, uint set) { return ((set < 32 ? sets.x >> set : sets.y >> (set - 32)) & 1) != 0; }
bool receives(uint2 lightSets, uint obj)
{
#if HAS_LIGHT_LINKING
    return linked(lightSets, obj == NONE ? 0 : gObjects[obj].receiverSet);
#else
    return true;
#endif
}

// Closest surface that is not passed through stochastically.
bool traceClosest(float3 o, float3 d, float tmin, float tmax, uint ray, inout uint h, inout uint transparent, out Hit hit)
{
    RayDesc r;
    r.Origin = o; r.Direction = d; r.TMin = tmin; r.TMax = tmax;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(gScene, RAY_FLAG_NONE, rayMask(ray), r);
#if HAS_ALPHA
    uint passed = 0;
#endif
    while (q.Proceed()) {
#if HAS_BOXES
        if (q.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE) {
            uint tri = triIndex(q.CandidateInstanceID(), 0, q.CandidatePrimitiveIndex());
            float t; float2 n;
            if (!hitBox(tri, q.CandidateObjectRayOrigin(), q.CandidateObjectRayDirection(), tmin, q.CommittedRayT(), t, n)) continue;
#if HAS_ALPHA
            if (q.CandidateProceduralPrimitiveNonOpaque() && (gMaterials[gTris[tri].mat & 0xffff].flags & 8) == 0) {
                float4 op = triOpacity(tri, q.CandidateInstanceID(), n, d, ray, t, h);
                float T = maxc(op.xyz);
                if (T > 0 && (T >= 1 || randHash(h) * (T + op.w) < T)) { passed++; continue; }
            }
#endif
            q.CommitProceduralPrimitiveHit(t);
            continue;
        }
#endif
#if HAS_ALPHA
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint tri = triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex());
            float4 op = triOpacity(tri, q.CandidateInstanceID(), q.CandidateTriangleBarycentrics(), d, ray, q.CandidateTriangleRayT(), h);
            if ((gMaterials[gTris[tri].mat & 0xffff].flags & 8) == 0) {
                float T = maxc(op.xyz);
                if (T > 0 && (T >= 1 || randHash(h) * (T + op.w) < T)) { passed++; continue; }
            }
            q.CommitNonOpaqueTriangleHit();
        }
#endif
    }
    hit = {};
    hit.t = tmax;
#if HAS_ALPHA
    transparent += passed;
#endif
    if (q.CommittedStatus() == COMMITTED_NOTHING) return false;
    hit.t = q.CommittedRayT();
    hit.tri = triIndex(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex());
    hit.obj = instanceObj(q.CommittedInstanceID(), hit.tri);
#if HAS_BOXES
    if (q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT) {
        float t;
        hitBox(hit.tri, q.CommittedObjectRayOrigin(), q.CommittedObjectRayDirection(), hit.t * 0.999, hit.t * 1.001, t, hit.bary);
        return true;
    }
#endif
    hit.bary = q.CommittedTriangleBarycentrics();
    return true;
}

// Transmittance of surfaces along a shadow ray.
float3 traceShadow(float3 o, float3 d, float tmax, uint transparent, uint2 shadowSets, inout uint h)
{
    RayDesc r;
    r.Origin = o; r.Direction = d; r.TMin = 0; r.TMax = tmax;
#if HAS_LIGHT_LINKING
    static const uint FLAGS = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_NON_OPAQUE;
#else
    static const uint FLAGS = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;
#endif
    RayQuery<FLAGS> q;
    q.TraceRayInline(gScene, FLAGS, rayMask(RAY_SHADOW), r);
    float3 T = 1;
    while (q.Proceed()) {
#if HAS_BOXES
        if (q.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE) {
            uint tri = triIndex(q.CandidateInstanceID(), 0, q.CandidatePrimitiveIndex());
            float t; float2 n;
            if (!hitBox(tri, q.CandidateObjectRayOrigin(), q.CandidateObjectRayDirection(), 0, tmax, t, n)) continue;
#if HAS_LIGHT_LINKING
            if (!linked(shadowSets, gObjects[instanceObj(q.CandidateInstanceID(), tri)].blockerSet)) continue;
#endif
#if HAS_ALPHA
            if (q.CandidateProceduralPrimitiveNonOpaque() && (gMaterials[gTris[tri].mat & 0xffff].flags & MAT_TRANSPARENT) != 0) {
                T *= triOpacity(tri, q.CandidateInstanceID(), n, d, RAY_SHADOW, t, h).xyz;
                transparent++;
                if (maxc(T) >= 1e-5 && transparent <= MAX_TRANSPARENT) continue;
            }
#endif
            q.CommitProceduralPrimitiveHit(t);
            continue;
        }
#endif
#if HAS_LIGHT_LINKING
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint tri = triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex());
            if (!linked(shadowSets, gObjects[instanceObj(q.CandidateInstanceID(), tri)].blockerSet)) continue;
            if ((gMaterials[gTris[tri].mat & 0xffff].flags & MAT_TRANSPARENT) == 0) { q.CommitNonOpaqueTriangleHit(); continue; }
        }
#endif
#if HAS_ALPHA
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint tri = triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex());
            T *= triOpacity(tri, q.CandidateInstanceID(), q.CandidateTriangleBarycentrics(), d, RAY_SHADOW, q.CandidateTriangleRayT(), h).xyz;
            transparent++;
            if (maxc(T) < 1e-5 || transparent > MAX_TRANSPARENT) q.CommitNonOpaqueTriangleHit();
        }
#endif
    }
    return q.CommittedStatus() == COMMITTED_NOTHING ? T : float3(0);
}

// Volumes -----------------------------------------------------------------------------------

struct VolCoef
{
    float3 s, a, e; float g;    // Scattering, absorption, emission and the phase function.
#if HAS_PHASES
    uint phase; float g2;       // 0 Henyey-Greenstein, 1 Fournier-Forand, 2 Draine.
    float3 picked; uint state;  // One of several phase functions is picked by its share of the scattering.
#endif
}
void addScatter(inout VolCoef k, float3 s, uint phase, float g, float g2)
{
    k.s += s;
#if HAS_PHASES
    float w = avg(s);
    if (w <= 0) return;
    k.state = hash(k.state ^ asuint(w) ^ asuint(k.s.x) * 31);
    if (all(k.picked == 0) || float(k.state >> 8) * (1.0 / 16777216.0) * avg(k.s) < w) { k.picked = s; k.phase = phase; k.g = g; k.g2 = g2; }
#else
    k.g = g;
#endif
}
#if HAS_PHASES
void addMie(inout VolCoef k, float3 s, float d)
{
    // Fit of Jendersie and d'Eon 2023.
    d = max(d, 0);
    float gh, gd, a, w, l = log(max(d, 1e-10));
    if (d <= 0.1) { gh = 13.8 * d * d; gd = 1.1456 * d * sin(9.29044 * d); a = 250; w = 0.252977 - 312.983 * pow(max(d, 1e-10), 4.3); }
    else if (d < 1.5) {
        gh = 0.862 - 0.143 * l * l;
        gd = 0.379685 * cos(1.19692 * cos((l - 0.238604) * (l + 1.00667) / (0.507522 - 0.15677 * l)) + 1.37932 * l + 0.0625835) + 0.344213;
        a = 250; w = 0.146209 * cos(3.38707 * l + 2.11193) + 0.316072 + 0.0778917 * l;
    } else if (d < 5) {
        gh = 0.0604931 * log(l) + 0.940256; gd = 0.500411 - 0.081287 / (-2 * l + tan(l) + 1.27551); a = 7.30354 * l + 6.31675;
        w = 0.026914 * (l - cos(5.68947 * (log(l) - 0.0292149))) + 0.3764;
    } else {
        gh = exp(-0.0990567 / (d - 1.67154)); gd = exp(-2.20679 / (d + 3.91029) - 0.428934); a = exp(3.62489 - 8.29288 / (d + 5.52825));
        w = exp(-0.599085 / (d - 0.641583) - 0.665888);
    }
    addScatter(k, s * (1 - w), 0, gh, 0);
    addScatter(k, s * w, 2, gd, a);
}
// Correction for the picked phase function when the shares differ between color channels.
float3 phaseWeight(VolCoef k) { return safeDiv(k.picked, k.s) * safeDiv(avg(k.s), avg(k.picked)); }

float phaseDraine(float c, float g, float a)
{
    if (abs(g) < 1e-3 && a > 0.999) return 0.1875 * INV_PI * (1 + c * c);
    if (abs(a) < 1e-3) return phaseHg(c, g);
    float g2 = g * g, f = 1 + g2 - 2 * g * c;
    return (1 - g2) * (1 + a * c * c) / ((1 + a * (1 + 2 * g2) / 3) * 4 * PI * f * sqrt(f));
}
float cbrtSigned(float x) { return sign(x) * pow(abs(x), 1.0 / 3.0); }
float draineCos(float g, float a, float u)
{
    if (abs(g) < 1e-3 && a > 0.999) a = 1;
    if (abs(g) < 1e-2) {
        float i = 1 / a, b = (3 + a) * i * (0.5 - u), v = -1 / cbrtSigned(b + sqrt(b * b + i * i * i));
        return 1 / v - v / a;
    }
    float g2 = g * g, g3 = g * g2, g4 = g2 * g2, g6 = g2 * g4, p2 = sqr(1 + g2);
    float T1a = a * (g4 - 1), T2 = -1296 * (g2 - 1) * (a - a * g2) * T1a * (4 * g2 + a * p2), T9 = 2 + g2 + g3 * (1 + 2 * g2) * (2 * u - 1), T3 = 3 * g2 * (1 + g * (2 * u - 1)) + a * T9;
    float T4a = 432 * T1a * T1a * T1a + T2 + 432 * (a * (1 - g2)) * T3 * T3, T10 = a * (2 * g4 - g2 - g6), T4b = 144 * T10, T4 = T4a + safeSqrt(-4 * T4b * T4b * T4b + T4a * T4a);
    float i3 = 1 / cbrtSigned(T4), T8 = 48 * 1.25992104989 * T10, T6 = (2 * T1a + T8 * i3 + 1 / (3 * 1.25992104989 * i3)) / (a * (1 - g2)), T5 = 6 * (1 + g2) + T6;
    float T7 = 6 * (1 + g2) - (8 * T3) / (a * (g2 - 1) * sqrt(T5)) - T6;
    return clamp((1 + g2 - 0.25 * sqr(safeSqrt(T7) - safeSqrt(T5))) / (2 * g), -1, 1);
}
float3 fournierSetup(float ior, float b)
{
    b = min(abs(b), 0.5 - 1e-3); ior = max(ior, 1 + 1e-3);
    float q = 3 * sqr(ior - 1), d90 = 2 / q, d180 = 4 / q, v = -log(2 * b * (d90 - 1) + 1) / log(d90);
    return float3(ior, v, (pow(d180, -v) - 1) / (d180 - 1));
}
float fournier(float c, float3 k, out float cdf)
{
    float v = k.y, s2 = max(0.5 * (1 - c), 1e-12), d = 4 * s2 / (3 * sqr(k.x - 1)), pd = pow(d, v), m = 1 - d, mp = 1 - pd, pf;
    if (abs(m) < 1e-3) {
        pf = v * ((v - 1) - (v + 1) / s2) / (8 * PI) + v * (v + 1) * m * (2 * (v - 1) - (2 * v + 1) / s2) / (24 * PI);
        cdf = 1 + v * (1 - s2) * (1 - 0.5 * (v + 1) * m);
    } else {
        pf = (v * m - mp + (d * mp - v * m) / s2) / (4 * PI * m * m * pd);
        cdf = (1 - pd * d - mp * s2) / (m * pd);
    }
    cdf += k.z / 8 * c * (1 - c * c);
    return pf + k.z / (16 * PI) * (3 * c * c - 1);
}
#endif
float phaseOf(VolCoef k, float c)
{
#if HAS_PHASES
    if (k.phase == 1) { float cdf; return abs(c) >= 1 ? 0 : fournier(c, fournierSetup(k.g, k.g2), cdf); }
    if (k.phase == 2) return phaseDraine(c, clamp(k.g, -0.999, 0.999), k.g2);
#endif
    return phaseHg(c, k.g);
}
float3 samplePhaseOf(VolCoef k, float3 d, float2 u, out float pdf)
{
#if HAS_PHASES
    if (k.phase != 0 && !(k.phase == 2 && abs(k.g2) < 1e-3)) {
        float c;
        if (k.phase == 2) { c = draineCos(clamp(k.g, -0.999, 0.999), k.g2, u.x); }
        else {
            float3 q = fournierSetup(k.g, k.g2);
            c = 0.64278760968;
            for (uint i = 0; i < 20; i++) {
                float cdf, pf = fournier(c, q, cdf), n = c + (cdf - u.x) / (TWO_PI * pf);
                if (n >= 1) n = max(lerp(c, 1, 0.5), 0.99);
                bool done = abs(c - n) < 1e-6;
                c = n;
                if (done) break;
            }
        }
        pdf = phaseOf(k, c);
        float3 a, b;
        basis(d, a, b);
        float s = safeSqrt(1 - c * c), phi = TWO_PI * u.y;
        return normalize(a * (s * cos(phi)) + b * (s * sin(phi)) + d * c);
    }
#endif
    return samplePhase(d, k.g, u, pdf);
}

bool volumeSegment(Volume v, float3 o, float3 invd, float tmin, float tmax, out float t0, out float t1)
{
    float3 a = (v.bmin - o) * invd, b = (v.bmax - o) * invd;
    float3 lo = min(a, b), hi = max(a, b);
    t0 = max(max(lo.x, lo.y), max(lo.z, tmin));
    t1 = min(min(hi.x, hi.y), min(hi.z, tmax));
    return t0 < t1;
}

// Walks the majorant cells of a volume along a ray.
struct Dda
{
    int3 c, step, n; float3 next, delta; float t, t1; uint base;
    static Dda create(Volume v, float3 o, float3 d, float3 invd, float t0, float t1)
    {
        Dda r;
        float3 size = (v.bmax - v.bmin) / float3(v.cells);
        float3 p = (o + d * t0 - v.bmin) / size;
        r.n = v.cells;
        r.c = clamp(int3(floor(p)), 0, v.cells - 1);
        r.step = select(d < 0, int3(-1), int3(1));
        r.next = (v.bmin + float3(r.c + select(d < 0, int3(0), int3(1))) * size - o) * invd;
        r.delta = abs(size * invd);
        r.t = t0; r.t1 = t1; r.base = v.cellBase;
        return r;
    }
    // Returns the current cell and its interval, then advances.
    [mutating] bool advance(out float2 cell, out float ta, out float tb)
    {
        cell = 0; ta = t; tb = t;
        if (t >= t1 || any(c < 0) || any(c >= n)) return false;
        cell = asfloat(gVolCells[base + uint(c.x + n.x * (c.y + n.y * c.z))]);
        float m = min(next.x, min(next.y, next.z));
        tb = max(min(m, t1), ta);
        t = m >= t1 ? t1 : tb;
        if (next.x == m) { c.x += step.x; next.x += delta.x; }
        else if (next.y == m) { c.y += step.y; next.y += delta.y; }
        else { c.z += step.z; next.z += delta.z; }
        return true;
    }
}

float4 volumeAttribute(Ctx c, uint slot)
{
    if (c.vol == NONE) return 0;
    Grid g = gGrids[gVolumes[c.vol].gridBase + slot];
    if (g.tex == NONE) return 0;
    float4 p = float4(c.P, 1);
    float3 q = float3(dot(g.toTex[0], p), dot(g.toTex[1], p), dot(g.toTex[2], p));
#ifdef STOCHASTIC_VOXELS
    uint3 n;
    gTex3D[NonUniformResourceIndex(g.tex)].GetDimensions(n.x, n.y, n.z);
    uint r = hash(hash(asuint(c.P.x), asuint(c.P.y)), hash(asuint(c.P.z), slot));
    float3 x = q * float3(n) - 0.5, f = floor(x);
    float3 u = float3(hash(r, 1) >> 8, hash(r, 2) >> 8, hash(r, 3) >> 8) / 16777216.0;
    q = (select(u < x - f, f + 1, f) + 0.5) / float3(n);
#endif
    float4 r = float4(gTex3D[NonUniformResourceIndex(g.tex)].SampleLevel(gVolSampler, q, 0).xxx, 1);
    if (g.channels > 1) {
        r.y = gTex3D[NonUniformResourceIndex(g.tex + 1)].SampleLevel(gVolSampler, q, 0).x;
        r.z = gTex3D[NonUniformResourceIndex(g.tex + 2)].SampleLevel(gVolSampler, q, 0).x;
    }
    if (g.channels > 3) {   // Colors of a simulation come multiplied by the density.
        r.w = gTex3D[NonUniformResourceIndex(g.tex + 3)].SampleLevel(gVolSampler, q, 0).x;
        if (r.w > 1e-6 && r.w != 1) r.xyz /= r.w;
        r.w = 1;
    }
    return r;
}

VolCoef volumeAt(uint vi, float3 P, float3 d, uint ray)
{
    Ctx c = {};
    c.P = P; c.I = -d; c.N = c.Ng = -d; c.vol = vi; c.ray = ray;
    VolCoef k = evalVolume(gVolumes[vi].mat, c);
    float s = gVolumes[vi].densityScale;
    k.s *= s; k.a *= s; k.e *= s;
#ifdef EXTINCTION_SCALE
    k.s *= EXTINCTION_SCALE; k.a *= EXTINCTION_SCALE;
#endif
    return k;
}

#if NUM_VOLUMES > 0
float3 volumeTransmittance(float3 o, float3 d, float tmax, inout uint h)
{
    float3 T = 1;
    float3 invd = 1 / d;
    for (uint i = 0; i < NUM_VOLUMES; i++) {
        Volume v = gVolumes[i];
        float t0, t1;
        if ((v.visibility & RAY_SHADOW) == 0 || !volumeSegment(v, o, invd, 0, tmax, t0, t1)) continue;
        Dda dda = Dda.create(v, o, d, invd, t0, t1);
        float2 cell; float ta, tb;
        while (dda.advance(cell, ta, tb)) {
            if (cell.x <= 0) continue;
            float t = ta;
            for (;;) {
                t -= log(1 - randHash(h)) / cell.x;
                if (t >= tb) break;
                VolCoef k = volumeAt(i, o + d * t, d, RAY_SHADOW);
                T *= max(1 - (k.s + k.a) / cell.x, 0);
                if (maxc(T) < 0.05) {       // Roulette.
                    if (randHash(h) < 0.5) return 0;
                    T *= 2;
                }
            }
        }
    }
    return T;
}

// Delta tracking to the first real collision in [0, tmax], then emission up to it.
bool volumeTrack(float3 o, float3 d, inout float tmax, uint ray, inout float3 thr, inout float3 emitted, out VolCoef at, inout uint h)
{
    float3 invd = 1 / d;
    at = {};
    bool any = false, scatter = false;
    float t0, t1;
    for (uint i = 0; i < NUM_VOLUMES; i++) {
        Volume v = gVolumes[i];
        if ((v.visibility & ray) == 0 || !volumeSegment(v, o, invd, 0, tmax, t0, t1)) continue;
        any = true;
        Dda dda = Dda.create(v, o, d, invd, t0, t1);
        float2 cell; float ta, tb;
        bool done = false;
        while (!done && dda.advance(cell, ta, tb)) {
            if (cell.x <= 0) continue;
            float t = ta;
            for (;;) {
                t -= log(1 - randHash(h)) / cell.x;
                if (t >= tb) break;
                VolCoef k = volumeAt(i, o + d * t, d, ray);
                float3 st = k.s + k.a;
                float p = maxc(st) / cell.x;
                if (randHash(h) < p) { tmax = t; at = k; scatter = true; done = true; break; }
            }
        }
    }
    if (!any) return false;
    for (uint i = 0; i < NUM_VOLUMES; i++) {
        Volume v = gVolumes[i];
        if ((v.visibility & ray) == 0 || !volumeSegment(v, o, invd, 0, tmax, t0, t1)) continue;
        Dda dda = Dda.create(v, o, d, invd, t0, t1);
        float2 cell; float ta, tb;
        while (dda.advance(cell, ta, tb)) {
            if (cell.y <= 0 || tb <= ta) continue;
            // Stratified samples; indirect rays get by with fewer.
            uint n = uint(clamp(ceil((tb - ta) / (v.voxel * (ray == RAY_CAMERA ? 2.5 : 6.0))), 1, 8));
            float dt = (tb - ta) / n;
            for (uint s = 0; s < n; s++) emitted += thr * dt * volumeAt(i, o + d * (ta + (s + randHash(h)) * dt), d, ray).e;
        }
    }
    if (scatter) {
        float3 st = at.s + at.a;
        thr *= at.s / maxc(st);
    }
    return scatter;
}

uint2 packHalf4(float4 v) { return f32tof16(clamp(v.xy, 0, 65504)) | f32tof16(clamp(v.zw, 0, 65504)) << 16; }
float4 unpackHalf4(uint2 v) { return float4(f16tof32(v & 0xffff), f16tof32(v >> 16)); }

#if CHEAP_VOLUMES
static const float SHADOW_STEP = 2.5, TRACK_STEP = 2;    // In averaged cells.
// Averaged cells instead of voxels, crossed in even steps with a random start.
uint coarseCell(Volume v, float3 P)
{
    int3 c = clamp(int3((P - v.bmin) / (v.bmax - v.bmin) * float3(v.coarse)), 0, v.coarse - 1);
    return v.coarseBase + uint(c.x + v.coarse.x * (c.y + v.coarse.y * c.z)) * 2;
}

// Like volumeTrack().
bool coarseTrack(float3 o, float3 d, inout float tmax, uint ray, inout float3 thr, inout float3 emitted, out VolCoef at, inout uint h)
{
    float3 invd = 1 / d;
    at = {};
    uint found = NONE;
    bool again = false;
    float3 sum = 0;
    for (uint pass = 0; pass < 2; pass++) {
        // Once more when a volume ends the ray in front of light that was counted before.
        if (pass > 0) { if (!again) break; sum = 0; }
        for (uint i = 0; i < NUM_VOLUMES; i++) {
            Volume v = gVolumes[i];
            float t0, t1;
            if ((v.visibility & ray) == 0 || !volumeSegment(v, o, invd, 0, tmax, t0, t1)) continue;
            uint n = uint(clamp(ceil((t1 - t0) / (v.step * TRACK_STEP)), 1, 32));
            float dt = (t1 - t0) / n, t = t0 + randHash(h) * dt, left = pass == 0 ? -log(1 - randHash(h)) / dt : 1e30;
            float3 e = 0;
            for (uint s = 0; s < n; s++, t += dt) {
                float4 k = unpackHalf4(gVolCells[coarseCell(v, o + d * t)]);
                if (k.w > left) {
                    tmax = min(t0 + (s + left / k.w) * dt, t1);
                    e += k.xyz * (left / k.w);
                    again = any(sum > 0);
                    found = i;
                    break;
                }
                left -= k.w;
                e += k.xyz;
            }
            sum += e * dt;
        }
    }
    emitted += thr * sum;
    if (found == NONE) return false;
    at = volumeAt(found, o + d * tmax, d, ray);
    float m = maxc(at.s + at.a);
    thr *= m > 0 ? at.s / m : float3(0);
    return true;
}

#endif

// Light left after all volumes on the way to a light.
float3 shadowVolumes(float3 o, float3 d, float tmax, inout uint h)
{
#if CHEAP_VOLUMES
    float3 invd = 1 / d, tau = 0;
    for (uint i = 0; i < NUM_VOLUMES; i++) {
        Volume v = gVolumes[i];
        float t0, t1;
        if ((v.visibility & RAY_SHADOW) == 0 || !volumeSegment(v, o, invd, 0, tmax, t0, t1)) continue;
        uint n = uint(clamp(ceil((t1 - t0) / (v.step * SHADOW_STEP)), 1, 48));
        float dt = (t1 - t0) / n, t = t0 + randHash(h) * dt;
        for (uint s = 0; s < n; s++, t += dt) tau += unpackHalf4(gVolCells[coarseCell(v, o + d * t) + 1]).xyz * dt;
    }
    return exp(-tau);
#else
    return volumeTransmittance(o, d, tmax, h);
#endif
}
#endif

#if HAS_MEDIA
// Volumes inside meshes and the one of the world. A ray keeps the meshes it is in, each as object << 16 | material.
bool isFilled(Material m) { return (m.volumeShader & 0xffff) != 0xffff; }
bool inMedium(uint4 m) { return HAS_WORLD_VOLUME != 0 || any(m != NONE); }
bool mediumVaries(uint4 m)
{
#if HAS_VARYING_MEDIA
#if HAS_WORLD_VOLUME
    if ((gMaterials[WORLD_VOLUME].flags & MAT_VOLUME_VARIES) != 0) return true;
#endif
    for (uint i = 0; i < 4; i++) if (m[i] != NONE && (gMaterials[m[i] & 0xffff].flags & MAT_VOLUME_VARIES) != 0) return true;
#endif
    return false;
}
void crossMedium(inout uint4 m, uint obj, uint mat, bool leaving)
{
    uint e = obj << 16 | mat;
    if (leaving) m = select(m == e, uint4(NONE), m);
    else if (all(m != e)) {
        if (m.x == NONE) m.x = e;
        else if (m.y == NONE) m.y = e;
        else if (m.z == NONE) m.z = e;
        else if (m.w == NONE) m.w = e;
    }
}
void joinVolume(inout VolCoef r, VolCoef k)
{
    r.a += k.a; r.e += k.e;
#if HAS_PHASES
    // One of the phase functions is picked by its share.
    float w = avg(k.s);
    if (w <= 0) return;
    r.state = hash(r.state ^ k.state ^ asuint(w));
    r.s += k.s;
    if (all(r.picked == 0) || float(r.state >> 8) * (1.0 / 16777216.0) * avg(r.s) < w) { r.picked = k.s; r.phase = k.phase; r.g = k.g; r.g2 = k.g2; }
#else
    r.s += k.s;
    if (any(k.s > 0)) r.g = k.g;
#endif
}
VolCoef mediumAt(uint4 m, float3 P, float3 d, uint ray)
{
    VolCoef r = {};
    Ctx c = {};
    c.P = P; c.I = -d; c.N = c.Ng = -d; c.vol = NONE; c.ray = ray;
#if HAS_WORLD_VOLUME
    joinVolume(r, evalVolume(WORLD_VOLUME, c));
#endif
    for (uint i = 0; i < 4; i++) {
        if (m[i] == NONE) continue;
        c.obj = m[i] >> 16;
        joinVolume(r, evalVolume(m[i] & 0xffff, c));
    }
    return r;
}

// Volumes that change with the position are handled in pieces, each with an upper bound from a few samples.
static const uint MEDIUM_PIECES = 16;
void mediumPiece(uint i, float tmax, out float a, out float b)
{
    if (tmax < 1e4) { a = tmax * i / MEDIUM_PIECES; b = tmax * (i + 1) / MEDIUM_PIECES; }
    else { a = i == 0 ? 0 : exp2(float(i)); b = i + 1 == MEDIUM_PIECES ? min(tmax, 1e6) : exp2(float(i + 1)); }
}

// Follows a ray for the distance tmax. With `shadow` only thr changes, to the light that is left. Otherwise this
// stops at the first collision, returns true and moves tmax there. The volume shader is large, so everything
// goes through the same call of it: uniform volumes, the samples for the upper bound and the collisions.
bool mediumTrack(uint4 m, float3 o, float3 d, inout float tmax, uint ray, bool shadow, inout float3 thr, inout float3 emitted, out VolCoef at, inout uint h)
{
    at = {};
    bool varies = mediumVaries(m);
    for (uint i = 0; i < (varies ? MEDIUM_PIECES : 1); i++) {
        float a = 0, b = tmax, bound = 0;
        if (varies) mediumPiece(i, tmax, a, b);
        float3 before = thr, e = 0;
        float from = a;
        for (uint n = 0; n < 260; n++) {
            float x;
            if (!varies) x = min(tmax * 0.5, 1e3);
            else if (n < 4) x = lerp(from, b, (n + randHash(h)) * 0.25);
            else {
                a -= log(1 - randHash(h)) / bound;
                if (a >= b) break;
                x = a;
            }
            VolCoef k = mediumAt(m, o + d * x, d, ray);
            float3 st = k.s + k.a;
            if (!varies) {
                float t = min(tmax, 1e9);
                if (shadow) { thr *= exp(-st * t); return false; }
                float3 pick = 1.0 / 3.0;
                bool hit = false;
                if (any(k.s > 0)) {
                    // The collision is picked for one color channel.
                    float3 w = thr * safeDiv(k.s, st);
                    float sum = w.x + w.y + w.z, r = randHash(h);
                    if (sum > 0) pick = w / sum;
                    float sc = r < pick.x ? st.x : r < pick.x + pick.y ? st.y : st.z;
                    float c = sc > 0 ? -log(1 - randHash(h)) / sc : 1e20;
                    if (c < t) { t = tmax = c; hit = true; }
                }
                float3 T = exp(-st * t);
                emitted += thr * k.e * select(st > 1e-6, (1 - T) / max(st, 1e-6), float3(t));
                if (hit) { thr *= k.s * T / dot(pick, st * T); at = k; }
                else thr *= any(k.s > 0) ? T / max(dot(pick, T), 1e-30) : T;
                return hit;
            }
            if (n < 4) {
                bound = max(bound, maxc(st));
                e += k.e * 0.25;
                if (n == 3) { bound *= 1.5; if (bound <= 0) break; }
                continue;
            }
            if (shadow) { thr *= max(1 - st / bound, 0); continue; }
            float p = min(maxc(st) / bound, 1);
            if (randHash(h) < p) {
                emitted += (before + thr) * 0.5 * e * (a - from);   // Up to here.
                thr *= k.s / maxc(st);
                at = k;
                tmax = a;
                return true;
            }
            thr *= max(bound - st, 0) / (bound * (1 - p));
        }
        if (shadow) { if (maxc(thr) < 1e-3) { thr = 0; return false; } }
        else emitted += (before + thr) * 0.5 * e * (b - from);
    }
    return false;
}
// Light left after distance t.
float3 mediumTransmittance(uint4 m, float3 o, float3 d, float t, inout uint h)
{
    if (!inMedium(m)) return 1;
    float3 T = 1, e = 0;
    VolCoef k;
    mediumTrack(m, o, d, t, RAY_SHADOW, true, T, e, k, h);
    return T;
}

#if HAS_OPEN_MEDIA
// Transmittance along a shadow ray through volumes whose meshes have no surface of their own.
float3 openMedia(uint4 m, float3 o, float3 d, float tmax, inout uint h)
{
    static const uint MOST = 16;
    float at[MOST];
    uint what[MOST], who[MOST];
    uint n = 0;
    RayDesc r;
    r.Origin = o; r.Direction = d; r.TMin = 0; r.TMax = tmax;
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(gScene, RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, rayMask(0x3f), r);
    while (q.Proceed()) {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint tri = triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex()), mat = gTris[tri].mat & 0xffff;
        if (!isFilled(gMaterials[mat]) || (gMaterials[mat].flags & MAT_TRANSPARENT) == 0 || n == MOST) continue;
        // Sorted while they come in.
        float t = q.CandidateTriangleRayT();
        uint i = n++;
        for (; i > 0 && at[i - 1] > t; i--) { at[i] = at[i - 1]; what[i] = what[i - 1]; who[i] = who[i - 1]; }
        at[i] = t; what[i] = tri; who[i] = instanceObj(q.CandidateInstanceID(), tri);
    }
    float3 T = 1;
    float from = 0;
    for (uint i = 0; i <= n; i++) {
        float to = i < n ? at[i] : tmax;
        T *= mediumTransmittance(m, o + d * from, d, to - from, h);
        if (i == n || maxc(T) < 1e-4) break;
        Tri t = gTris[what[i]];
        float3 Ng = cross(t.e1, t.e2);
#if HAS_INSTANCES
        if ((t.mat & PRIM_LOCAL) != 0) Ng = toWorldNormal(who[i], Ng);
#endif
        crossMedium(m, who[i], t.mat & 0xffff, dot(Ng, d) > 0);
        from = to;
    }
    return T;
}
#endif
#endif

float phaseHg(float c, float g)
{
    if (abs(g) < 1e-3) return INV_PI * 0.25;
    float k = 1 + g * g - 2 * g * c;
    return INV_PI * 0.25 * (1 - g * g) / (k * sqrt(k));
}
float3 samplePhase(float3 d, float g, float2 u, out float pdf)
{
    float c;
    if (abs(g) < 1e-3) c = 1 - 2 * u.x;
    else { float s = (1 - g * g) / (1 - g + 2 * g * u.x); c = (1 + g * g - s * s) / (2 * g); }
    pdf = phaseHg(c, g);
    float3 a, b;
    basis(d, a, b);
    float s = safeSqrt(1 - c * c), phi = TWO_PI * u.y;
    return normalize(a * (s * cos(phi)) + b * (s * sin(phi)) + d * c);
}

// Lights ------------------------------------------------------------------------------------

#if CPU
void cpuAdd(RWByteAddressBuffer b, uint at, float v) { __target_switch { case cpp: __intrinsic_asm "cpuAdd($0, $1, $2)"; } }
void cpuClaim(RWStructuredBuffer<uint> b, uint i, uint key, out uint prev) { __target_switch { case cpp: __intrinsic_asm "cpuClaim($0, $1, $2, $3)"; } }
void addTo(uint at, float v) { cpuAdd(gCellSums, at, v); }
void claimCell(uint i, uint key, out uint prev) { cpuClaim(gCells, i, key, prev); }
#else
void addTo(uint at, float v) { float prev; gCellSums.InterlockedAddF32(at, v, prev); }
void claimCell(uint i, uint key, out uint prev) { InterlockedCompareExchange(gCells[i], 0, key, prev); }
#endif

// Hash grid cell for a point, sized relative to its distance from the camera.
uint lightCell(float3 P, float3 N, bool volume, bool insert)
{
    float dist = length(P - gP.camToWorld[3].xyz);
    float lod = floor(log2(max(dist, 0.5) * CELL_SCALE));
    int3 q = int3(floor(P * exp2(-lod)));
    float3 a = abs(N);
    uint face = volume ? 6 : (a.x > a.y && a.x > a.z) ? (N.x > 0 ? 0 : 1) : a.y > a.z ? (N.y > 0 ? 2 : 3) : (N.z > 0 ? 4 : 5);
    uint k = hash(hash(uint(q.x), uint(q.y)), hash(uint(q.z), uint(int(lod) + 64) * 8 + face));
    uint slot = k % (NUM_CELLS - 1) + 1, key = hash(k) | 1u;
    for (uint i = 0; i < 8; i++) {
        uint s = (slot + i) % NUM_CELLS;
        if (s == 0) continue;
        uint cur = gCells[s];
        if (cur == key) return s;
        if (cur == 0) {
            if (!insert) return 0;
            uint prev;
            claimCell(s, key, prev);
            if (prev == 0 || prev == key) return s;
        }
    }
    return 0;
}
float cellCdf(uint cell, uint g) { return asfloat(gCells[NUM_CELLS + cell * NUM_GROUPS + g]); }
float groupPdf(uint cell, uint g) { return cellCdf(cell, g) - (g > 0 ? cellCdf(cell, g - 1) : 0); }

struct LightSample
{
    float3 L; float dist;
    float3 Le;              // Divided by the density.
    float pdf;              // Solid angle density including light selection.
    uint group;
    float select;
    uint visibility;
    bool shadow, mis;
    uint2 lightSets, shadowSets;
#if NUM_LIGHT_GROUPS > 0
    uint lightGroup;
#endif
}

#if HAS_LIGHT_TREES
// Emission of a lamp's node tree towards -L, seen from distance t.
float3 lampShader(Light l, float3 P, float3 L, float t, uint ray, inout uint h)
{
    if (l.material == NONE) return 1;
    Ctx c = {};
    c.P = P + L * min(t, 1e10);
    c.I = -L;
    c.N = c.Ng = l.type == 3 ? -l.axisZ : -L;
    c.obj = c.vol = c.tri = NONE;
    c.ray = ray; c.rayLength = l.type == 1 ? 1e10 : t;
    float3 v = c.P - l.pos;
    c.lampP = float3(dot(v, l.axisX), dot(v, l.axisY), dot(v, l.axisZ));
    c.lampN = float3(dot(c.N, l.axisX), dot(c.N, l.axisY), dot(c.N, l.axisZ));
    if (l.type == 3) c.uv = float2(c.lampP.x / l.sizeX, c.lampP.y / l.sizeY) + 0.5;
    else c.uv = float2(0.5 - atan2(c.lampN.x, c.lampN.y) / TWO_PI, 1 - acos(clamp(c.lampN.z, -1, 1)) * INV_PI);
    Bsdf b = {};
    evalSurface(l.material, c, b, h);
    return b.emission;
}
#endif

#if HAS_WORLD_LIGHT
// Sampling of the world by its brightness, stored as a map of directions.
float3 worldDirection(float2 u)
{
    float phi = TWO_PI * u.x - PI, theta = PI * u.y, s = sin(theta);
    return float3(s * cos(phi), s * sin(phi), cos(theta));
}
float worldPdf(float3 d)
{
    float2 u = float2((atan2(d.y, d.x) + PI) / TWO_PI, acos(clamp(d.z, -1, 1)) * INV_PI);
    uint x = min(uint(u.x * WORLD_W), WORLD_W - 1), y = min(uint(u.y * WORLD_H), WORLD_H - 1), row = WORLD_H + y * WORLD_W;
    float py = gWorldCdf[y] - (y > 0 ? gWorldCdf[y - 1] : 0), px = gWorldCdf[row + x] - (x > 0 ? gWorldCdf[row + x - 1] : 0);
    float s = safeSqrt(1 - d.z * d.z);
    return s > 1e-6 ? px * py * WORLD_W * WORLD_H / (TWO_PI * PI * s) : 0;
}
uint worldFind(uint first, uint n, inout float u)
{
    uint a = 0, b = n - 1;
    while (a < b) {
        uint m = (a + b) / 2;
        if (gWorldCdf[first + m] > u) b = m; else a = m + 1;
    }
    float lo = a > 0 ? gWorldCdf[first + a - 1] : 0, hi = gWorldCdf[first + a];
    u = hi > lo ? clamp((u - lo) / (hi - lo), 0, 0.99999) : 0.5;
    return a;
}
float3 worldSample(float2 u, out float pdf)
{
    uint y = worldFind(0, WORLD_H, u.y), x = worldFind(WORLD_H + y * WORLD_W, WORLD_W, u.x);
    float3 d = worldDirection(float2((x + u.x) / WORLD_W, (y + u.y) / WORLD_H));
    pdf = worldPdf(d);
    return d;
}
#endif

float spotFactor(Light l, float3 L)     // L points from the light to the surface.
{
    float3 v = float3(dot(L, l.axisX), dot(L, l.axisY), dot(L, -l.axisZ));
    if (v.z <= 0) return 0;
    float3 s = float3(v.x / l.sizeX, v.y / l.sizeY, v.z);
    float c = s.z / length(s);
    if (c <= l.spotAngle) return 0;
    float t = l.spotSmooth > 0 ? saturate((c - l.spotAngle) / l.spotSmooth) : 1;
    return t * t * (3 - 2 * t);
}
float areaSpread(Light l, float c)
{
    if (l.spread >= PI - 1e-3) return 1;
    float h = l.spread * 0.5, ta = tan(h), s = safeSqrt(1 - c * c) / max(c, 1e-6);
    float norm = ta - h > 1e-4 ? 1 / (ta - h) : 3 / (ta * ta * ta);
    return max((ta - s) * norm, 0);
}

// Radiance, distance and density for direction L from P, without selection probability.
bool lightHit(Light l, float3 P, float3 L, out float t, out float3 Le, out float pdf)
{
    t = 0; Le = 0; pdf = 0;
    if (l.type == 1) {
        float c = dot(L, l.axisZ), cm = l.spotAngle;
        if (l.radius <= 0 || c < cm) return false;
        t = 1e20; pdf = 1 / (TWO_PI * (1 - cm));
        Le = l.strength;
        return true;
    }
    float3 v = l.pos - P;
    if (l.type == 3) {
        float c = dot(-L, -l.axisZ);
        if (c <= 0) return false;
        t = dot(v, -l.axisZ) / dot(L, -l.axisZ);
        if (t <= 0) return false;
        float3 q = P + L * t - l.pos;
        float2 uv = float2(dot(q, l.axisX) / l.sizeX, dot(q, l.axisY) / l.sizeY);
        bool ell = (l.flags & 8) != 0;
        if (ell ? dot(uv, uv) > 0.25 : any(abs(uv) > 0.5)) return false;
        float A = l.sizeX * l.sizeY * (ell ? PI / 4 : 1);
        pdf = t * t / (c * A);
        Le = l.strength * areaSpread(l, c);
        return true;
    }
    float d2 = dot(v, v);
    if ((l.flags & 1) != 0) {               // Sphere.
        float r2 = l.radius * l.radius, b = dot(v, L), disc = b * b - d2 + r2;
        if (d2 <= r2 || disc < 0 || b <= 0) return false;
        t = b - sqrt(disc);
        pdf = 1 / (TWO_PI * (1 - safeSqrt(1 - r2 / d2)));
    } else {                                // Disk facing the point.
        float d = sqrt(d2);
        float3 n = v / d;
        float c = dot(n, L);
        if (c <= 0) return false;
        t = d / c;
        float3 q = P + L * t - l.pos;
        if (dot(q, q) > l.radius * l.radius) return false;
        pdf = t * t / (c * PI * l.radius * l.radius);
    }
    Le = l.strength;
    if (l.type == 2) Le *= spotFactor(l, -L);
    return true;
}

bool sampleLight(float3 P, float pick, float2 u, uint cell, inout uint h, out LightSample s)
{
    s = {};
#if NUM_GROUPS > 0
    // Group by binary search in the cell's distribution.
    uint lo = 0, hi = NUM_GROUPS - 1;
    while (lo < hi) {
        uint m = (lo + hi) / 2;
        if (cellCdf(cell, m) > pick) hi = m; else lo = m + 1;
    }
    float p0 = lo > 0 ? cellCdf(cell, lo - 1) : 0, sel = cellCdf(cell, lo) - p0;
    if (sel <= 0) return false;
    pick = saturate((pick - p0) / sel);
    s.group = lo; s.select = sel;
    Group g = gGroups[lo];
    uint a = g.first, b = g.first + g.count - 1;
    while (a < b) {
        uint m = (a + b) / 2;
        if (gEmitters[m].cdf > pick) b = m; else a = m + 1;
    }
    Emitter e = gEmitters[a];
    s.shadow = true; s.mis = true; s.visibility = 63; s.lightSets = s.shadowSets = NONE;
    if ((e.index & 0x80000000u) != 0) {
        Light l = gLights[e.index & 0x7fffffffu];
        s.visibility = l.visibility;
        s.shadow = (l.flags & 2) != 0;
        s.mis = (l.flags & 4) != 0;
        s.lightSets = l.lightSets; s.shadowSets = l.shadowSets;
#if NUM_LIGHT_GROUPS > 0
        s.lightGroup = l.lightGroup;
#endif
#if HAS_WORLD_LIGHT
        if (l.type == 4) {
            s.L = worldSample(u, s.pdf);
            s.dist = 1e20;
            s.mis = true;
            if (!(s.pdf > 0)) return false;
            s.Le = evalBackground(s.L, RAY_DIFFUSE, h) / (s.pdf * sel);
            s.pdf *= sel;
            return any(s.Le > 0);
        }
#endif
        float3 A, B;
        if (l.type == 1) {
            float z = 1 - u.x * (1 - l.spotAngle), r = safeSqrt(1 - z * z);
            s.L = normalize(l.axisX * (r * cos(TWO_PI * u.y)) + l.axisY * (r * sin(TWO_PI * u.y)) + l.axisZ * z);
        } else if (l.type == 3) {
            float2 q = (l.flags & 8) != 0 ? sampleDisk(u) * 0.5 : u - 0.5;
            s.L = normalize(l.pos + l.axisX * (q.x * l.sizeX) + l.axisY * (q.y * l.sizeY) - P);
        } else {
            float3 v = l.pos - P;
            float d2 = dot(v, v);
            float3 n = v / sqrt(d2);
            basis(n, A, B);
            if ((l.flags & 1) != 0) {
                float r2 = l.radius * l.radius;
                if (d2 <= r2) return false;
                float z = 1 - u.x * (1 - safeSqrt(1 - r2 / d2)), r = safeSqrt(1 - z * z);
                s.L = normalize(A * (r * cos(TWO_PI * u.y)) + B * (r * sin(TWO_PI * u.y)) + n * z);
            } else {
                float2 q = sampleDisk(u) * l.radius * 0.99999;
                s.L = normalize(v + A * q.x + B * q.y);
            }
        }
        float3 Le;
        if (l.type == 1 && l.radius <= 0) { s.dist = 1e20; s.pdf = 1; s.Le = l.strength; s.mis = false; }
        else {
            if (!lightHit(l, P, s.L, s.dist, Le, s.pdf) || s.pdf <= 0) return false;
            s.Le = Le / s.pdf;
        }
#if HAS_LIGHT_TREES
        s.Le *= lampShader(l, P, s.L, s.dist, RAY_DIFFUSE, h);
#endif
    } else {
        Tri t = gTris[e.index];
        s.lightSets = gObjects[t.obj].lightSets; s.shadowSets = gObjects[t.obj].shadowSets;
#if NUM_LIGHT_GROUPS > 0
        s.lightGroup = gObjects[t.obj].lightGroup;
#endif
        float su = sqrt(u.x);
        float2 bary = float2(su * (1 - u.y), su * u.y);
        Ctx c = surfaceContext(t, e.index, t.obj, bary, float3(0, 0, 1));
        float3 v = c.P - P;
        float d2 = dot(v, v);
        if (d2 < 1e-10) return false;
        s.dist = sqrt(d2);
        s.L = v / s.dist;
        float3 cr = cross(t.e1, t.e2);
#if HAS_INSTANCES
        if ((t.mat & PRIM_LOCAL) != 0) cr = cross(toWorldDir(t.obj, t.e1), toWorldDir(t.obj, t.e2));
#endif
        float area = 0.5 * length(cr), cs = abs(dot(s.L, c.Ng));
        if (cs < 1e-6 || area <= 0) return false;
        c = surfaceContext(t, e.index, t.obj, bary, s.L);
        c.ray = RAY_DIFFUSE; c.rayLength = s.dist;
        s.pdf = d2 / (cs * area) * e.pdf;
        uint mat = t.mat & 0xffff;
        float o = evalOpacity(mat, c, h).w;
        if (o <= 0) return false;
        Bsdf em = {};
        evalSurface(mat, c, em, h);
        s.Le = em.emission * o / s.pdf;
        s.dist *= 0.9999;
    }
    s.Le /= sel;
    s.pdf *= sel;
    return any(s.Le > 0);
#else
    return false;
#endif
}

// Light lost by Cycles ------------------------------------------------------------------------
// Cycles is not free of bias, and images only match when the same light is missing. Lamps lose light
// in two places: samples are clamped, and a lamp that ends a ray segment inside a volume is not
// divided by the Russian roulette probability of that segment. How much is lost depends on how often
// the light tree picks the lamp, because that decides how much light arrives by BSDF sampling.

float sinFromCos(float c) { return safeSqrt(1 - c * c); }

// Largest and smallest importance of a cluster of lights, light_tree_importance() in Cycles.
float2 clusterImportance(float3 N, bool trans, float3 toC, float cu, float3 axis, float co, float coe, float ceo, float dMax, float dMin, float energy)
{
    float su = sinFromCos(cu), ci = dot(toC, N);
    if (trans) ci = abs(ci);
    float si = sinFromCos(ci);
    float inMin = ci >= cu ? 1 : ci * cu + si * su;
    if (!trans && inMin < 0) return 0;
    float inMax = max(ci * cu - si * su, 0);
    float c = dot(axis, -toC), s = sinFromCos(c), cm = c * cu + s * su, so = sinFromCos(co);
    float outMin;
    if (c >= cu || cm >= co) outMin = 1;
    else if (cm > coe) outMin = cm * co + sinFromCos(cm) * so;
    else return 0;
    float hi = abs(inMin * energy * outMin) / (dMin * dMin), lo = 0, cp = c * cu - s * su;
    if (c >= 0 && cu >= 0 && cp >= ceo) lo = abs(inMax * energy * (cp * co - sinFromCos(cp) * so)) / (dMax * dMax);
    return float2(hi, lo);
}

float2 nodeImportance(TreeNode n, float3 P, float3 N, bool trans)
{
    float3 toC = -n.axis;
    float cu, d = 1;
    if (n.kind == 4) cu = max(n.cosOE, -1);
    else {
        float3 c = 0.5 * (n.bmin + n.bmax), e = n.bmax - c, v = c - P;
        if (!trans && dot(N, v) + dot(abs(N), e) <= 0) return 0;
        float r2 = dot(e, e), d2 = dot(v, v);
        cu = d2 <= r2 ? -1 : safeSqrt(1 - r2 / d2);
        toC = safeNormalize(v);
        d = sqrt(max(d2, 0.25 * r2));
    }
    return clusterImportance(N, trans, toC, cu, n.axis, n.cosO, n.cosOE, n.cosEO, d, d, n.energy);
}

float2 emitterImportance(uint index, float3 P, float3 N, bool trans)
{
    TreeNode n = gTree[index];
    if (n.kind != 3) return nodeImportance(n, P, N, trans);
    Light l = gLights[n.a];
    float3 v = l.pos - P, axis = n.axis, toC = safeNormalize(v);
    float dMin = length(v), dMax = dMin, cu, energy = n.energy, co = n.cosO, coe = n.cosOE, ceo = n.cosEO;
    if (l.type == 1) { toC = -axis; cu = n.cosOE; dMin = 1; dMax = 1 / cu; }
    else if (l.type == 3) {
        float3 eu = l.axisX * l.sizeX, ev = l.axisY * l.sizeY;
        cu = 1;
        for (uint i = 0; i < 4; i++) {
            float3 k = v + eu * ((i & 1) != 0 ? 0.5 : -0.5) + ev * ((i & 2) != 0 ? 0.5 : -0.5);
            cu = min(cu, dot(toC, safeNormalize(k)));
            dMax = max(dMax, length(k));
        }
        if (!trans && (dot(axis, toC) >= 0 || dot(N, v) + abs(dot(N, eu)) + abs(dot(N, ev)) <= 0)) return 0;
    } else {
        if ((l.flags & 1) == 0) { dMax = sqrt(l.radius * l.radius + dMin * dMin); cu = dMin / dMax; }
        else if (dMin > l.radius) { cu = safeSqrt(1 - sqr(l.radius / dMin)); dMax = dMin / cu; }
        else { cu = -1; dMin = dMax = l.radius * 0.70710678; }
        if (l.type == 0) { axis = -toC; co = 1; coe = ceo = 0; }
        else {
            float c = cos(max(acos(clamp(dot(axis, -toC), -1, 1)) - acos(cu), 0));
            energy *= l.spotSmooth > 0 ? smoothstep(0, 1, (c - n.cosOE) / l.spotSmooth) : float(c > n.cosOE);
        }
    }
    return clusterImportance(N, trans, toC, cu, axis, co, coe, ceo, dMax, dMin, energy);
}

float2 childImportance(uint index, float3 P, float3 N, bool trans)
{
    TreeNode n = gTree[index];
    if ((n.kind == 1 || n.kind == 4) && n.b < 2) return n.b == 0 ? float2(0) : emitterImportance(n.a, P, N, trans);
    return nodeImportance(n, P, N, trans);
}

// Probability of picking a lamp for a surface point, light_tree_pdf() in Cycles.
float treePdf(float3 P, float3 N, bool trans, uint lamp)
{
#if NUM_FORWARD_LIGHTS > 0
    if (gTree[lamp].kind == 0) return 0;
    uint target = gTree[lamp].a, trail = gTree[lamp].b, i = NUM_FORWARD_LIGHTS;
    float pdf = 1;
    for (uint guard = 0; guard < 32 && pdf > 0; guard++) {
        TreeNode n = gTree[i];
        if (n.kind == 1 || n.kind == 4) {
            float2 sum = 0, t = 0;
            uint num = 0;
            for (uint k = 0; k < n.b; k++) {
                float2 x = emitterImportance(n.a + k, P, N, trans);
                num += x.x > 0 ? 1 : 0;
                sum += x;
                if (n.a + k == target) t = x;
            }
            return t.x > 0 ? pdf * 0.5 * (t.x / sum.x + (sum.y > 0 ? t.y / sum.y : 1.0 / num)) : 0;
        }
        float2 l = childImportance(n.a, P, N, trans), r = childImportance(n.b, P, N, trans);
        float hi = l.x + r.x, lo = l.y + r.y;
        if (hi <= 0) return 0;
        float left = 0.5 * (l.x / hi + (lo > 0 ? l.y / lo : 0.5 * (float(l.x > 0) + float(r.x == 0))));
        bool right = (trail & 1) != 0;
        trail >>= 1;
        pdf *= right ? 1 - left : left;
        i = right ? n.b : n.a;
    }
#endif
    return 0;
}

// Russian roulette of Cycles along a ray: every side of a volume that is crossed plays once and
// divides the throughput T of the paths that are left. Returns the growth of T until distance t.
float rouletteGrowth(float3 o, float3 d, float t, float T, out bool inside)
{
    inside = false;
    float T0 = T;
#if NUM_VOLUMES > 0
    float3 invd = 1 / d;
    for (uint i = 0; i < NUM_VOLUMES; i++) {
        float t0, t1;
        if (!volumeSegment(gVolumes[i], o, invd, 0, 1e20, t0, t1)) continue;
        if (t0 > 0 && t0 < t && T < 1) T = sqrt(T);
        if (t1 < t && T < 1) T = sqrt(T);
        if (t0 < t && t < t1) inside = true;
    }
#endif
    return T0 > 0 ? T / T0 : 1;
}

static bool gLearning;   // The first samples learn which lights matter where, see csMainLearn.

// S: light of an unclamped sample that hits the lamp, up: its growth by roulette, q: share that is
// left of such hits, pb and pt: densities of BSDF and light sampling.
float shareWith(float S, float up, float q, float limit, float pb, float pt)
{
    float wf = powerHeuristic(pb, pt), wn = 1 - wf;
    float kf = min(limit / max(S * up * wf, 1e-20), 1), kn = pt > 0 ? min(limit / max(S * pb / pt * wn, 1e-20), 1) : 1;
    return wf * kf * q + wn * kn;
}

// Share of the light of a lamp that is left in Cycles on average. P and N belong to the surface, which
// is lit from direction L at distance t. thr is the throughput of Cycles after sampling L, bounce the
// number of bounces before the surface, pb and pl the densities of BSDF and lamp for direction L.
float lampShare(uint lamp, uint cell, float3 P, float3 N, bool trans, uint bounce, float3 L, float t, float3 thr, float3 Le, float pb, float pl)
{
#if CYCLES_LOSS && NUM_FORWARD_LIGHTS > 0
    float limit = (bounce > 0 ? CLAMP_INDIRECT : CLAMP_DIRECT) * 3;
    if (limit <= 0) limit = 3e38;
    float3 c = abs(thr * Le);
    float S = c.x + c.y + c.z, up = 1, q = 1;
    if (bounce + 1 > MIN_BOUNCES) {
        bool inside;
        float T = maxc(thr);
        up = rouletteGrowth(P, L, t, T, inside);
        if (inside) q = min(sqrt(T * up), 1);
    }
    if (q == 1 && S * up <= limit) return 1;
    // The tree is expensive, so only the first samples (csMainLearn) use it. They also store how much
    // the other lights of the tree weigh against this lamp, which hardly changes within a light cell.
    TreeNode l = gTree[lamp];
    if (l.kind == 0) return shareWith(S, up, q, limit, pb, 0);
    float3 v = gLights[lamp].pos - P;
    float d2 = max(dot(v, v), 1e-6), w = l.energy * max(dot(v, N), 0.05 * sqrt(d2)) / (d2 * sqrt(d2)), pick;
    uint slot = (NUM_CELLS * NUM_GROUPS + (cell * NUM_FORWARD_LIGHTS + lamp) * 2) * 4;
    if (gLearning) {
        pick = treePdf(P, N, trans, lamp);
        if (cell != 0) {
            addTo(slot, log(max(w, 1e-12) * (1 / clamp(pick, 1e-6, 0.999999) - 1)));
            addTo(slot + 4, 1);
        }
    } else {
        float2 k = gCellSums.Load<float2>(slot);
        pick = w / (w + (cell != 0 && k.y > 0 ? exp(k.x / k.y) : l.cosO));
    }
    return shareWith(S, up, q, limit, pb, pl * pick);
#else
    return 1;
#endif
}
