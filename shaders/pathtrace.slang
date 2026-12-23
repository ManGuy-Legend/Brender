// Path tracer: entry points and the integrator loop.
#include "scene_gen.slang"

// Limits the energy of a single contribution, the way Cycles clamps samples.
float3 clampSample(float3 v, uint bounce)
{
    if (any(!isfinite(v))) return 0;
    float limit = bounce > 0 ? CLAMP_INDIRECT : CLAMP_DIRECT;
    if (limit > 0) {
        float s = abs(v.x) + abs(v.y) + abs(v.z);
        if (s > limit * 3) v *= limit * 3 / s;
    }
    return v;
}

#define TRAINING (gLearning && (gP.training & 1) != 0)

// Debugging aid: ESTIMATOR 1 keeps light sampling only, 2 keeps lights and emitters hit by sampled directions only.
float misWeight(float a, float b, bool nee)
{
#if ESTIMATOR == 1
    return nee ? 1 : 0;
#elif ESTIMATOR == 2
    return nee ? 0 : 1;
#else
    return powerHeuristic(a, b);
#endif
}

// Debugging aid: with COMPONENTS defined (brender-cli --components <mask>), only the picked classes of
// light transport are kept. Bits: 0 volume emission seen directly, 1 surface emission seen directly,
// 2 direct diffuse, 3 direct glossy, 4 surface emission and 5 volume emission after one bounce,
// 6 glossy and 7 diffuse light after a diffuse bounce, 8 light scattered in volumes, 9 light after
// another first bounce, 10 light after more bounces, 11 emission and lights hit after more bounces.
float3 component(uint kind, float3 v)
{
#ifdef COMPONENTS
    return ((gP.training >> (8 + kind)) & 1) != 0 ? v : float3(0);
#else
    return v;
#endif
}

float2 filterOffset(float2 u)
{
    float2 x = u * (FILTER_SIZE - 1);
    uint2 i = uint2(x);
    float2 f = x - i;
    return float2(lerp(gFilter[i.x], gFilter[min(i.x + 1, FILTER_SIZE - 1)], f.x), lerp(gFilter[i.y], gFilter[min(i.y + 1, FILTER_SIZE - 1)], f.y));
}

float2 lensPoint(float2 lens)
{
    float2 q;
    if (gP.blades >= 3) {
        float n = gP.blades, c = floor(lens.x * n), a = TWO_PI / n;
        lens.x = lens.x * n - c;
        float r = sqrt(lens.y), s = c * a + gP.bladeRotation;
        q = lerp(float2(cos(s), sin(s)), float2(cos(s + a), sin(s + a)), lens.x) * r;
    } else q = sampleDisk(lens);
    return q * gP.lensRadius * float2(1 / gP.bladeRatio, 1);
}

#if PANORAMA >= 0
// Direction in camera space with x forward and z up, zero outside of the image. See projection.h in Cycles.
float3 fisheye(float theta, float2 p, float r)
{
    float phi = r > 0 ? acos(clamp(p.x / r, -1, 1)) : 0;
    if (p.y < 0) phi = -phi;
    return float3(cos(theta), -cos(phi) * sin(theta), sin(phi) * sin(theta));
}
float3 panorama(float2 u)
{
#if PANORAMA == 0
    float phi = PANO_RANGE.x * u.x + PANO_RANGE.y, theta = PANO_RANGE.z * u.y + PANO_RANGE.w;
    return float3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta));
#elif PANORAMA == 1
    float2 p = u * 2 - 1;
    float r = length(p);
    return r > 1 ? float3(0) : fisheye(r * PANO_FOV * 0.5, p, r);
#elif PANORAMA == 2
    float2 p = (u - 0.5) * PANO_SENSOR;
    float r = length(p);
    return r > 2 * PANO_LENS * sin(PANO_FOV * 0.25) ? float3(0) : fisheye(2 * asin(r / (2 * PANO_LENS)), p, r);
#elif PANORAMA == 3
    float3 d = float3(2 * u.x - 1, 0, 2 * u.y - 1);
    if (dot(d, d) > 1) return 0;
    d.y = -safeSqrt(1 - dot(d, d));
    d = 2 * -d.y * d + float3(0, 1, 0);
    return d;
#elif PANORAMA == 4
    float2 p = (u - 0.5) * PANO_SENSOR;
    float r = length(p), theta = -(PANO_BIAS + dot(PANO_POLYNOMIAL, float4(r, r * r, r * r * r, r * r * r * r)));
    return abs(theta) > 0.5 * PANO_FOV ? float3(0) : fisheye(theta, p, r);
#elif PANORAMA == 5
    return normalize(float3(1, tan((0.5 - u.x) * PI / 2), tan((u.y - 0.5) * PI / 2)));
#else
    float theta = lerp(PANO_RANGE.x, PANO_RANGE.y, u.x);
    return normalize(float3(cos(theta), sin(theta), lerp(PANO_RANGE.z, PANO_RANGE.w, u.y)));
#endif
}
#endif

// Returns false where a panoramic camera sees nothing.
// `offset` from the center of the pixel, `lens`: point on the lens.
bool cameraRayAt(uint2 px, float2 offset, float2 lens, float time, out float3 o, out float3 d, out float tmin, out float tmax)
{
    float2 p = (float2(px) + 0.5 + offset) / float2(gP.size) * 2 - 1;
    float4x4 m = gP.camToWorld;
    float focus = gP.focus, zoom = 1;
#if HAS_CAMERA_MOTION
    for (uint i = 0; i < 4; i++) m[i] = lerp(m[i], gP.cameraEnd[i], time);
    for (uint i = 0; i < 3; i++) m[i].xyz = normalize(m[i].xyz);
    focus = lerp(focus, gP.focusEnd, time);
    zoom = gP.lensEnd;
#endif
    float3 X = m[0].xyz, Y = m[1].xyz, Z = m[2].xyz;
    o = m[3].xyz;
    d = -Z;
    tmin = gP.clipStart; tmax = gP.clipEnd;
#if PANORAMA >= 0
    float3 v = panorama(p * 0.5 + 0.5 + float2(gP.shiftX, gP.shiftY));
    if (all(v == 0)) return false;
#if HAS_DOF
    float2 q = lens;
    float3 U = normalize(float3(1, 0, 0) - v.x * v), W = normalize(cross(v, U)), at = U * q.x + W * q.y;
    v = normalize(v * focus - at);
#else
    float3 at = 0;
#endif
#if PANORAMA == 3
    o += X * at.x + Y * at.z - Z * -at.y;
    d = normalize(X * v.x + Y * v.z + Z * v.y);
#else
    o += -X * at.y + Y * at.z - Z * at.x;
    d = normalize(-X * v.y + Y * v.z - Z * v.x);
#endif
    return true;
#else
    if (gP.cameraType == 1) {
        o += X * (p.x * gP.orthoX + gP.shiftX) + Y * (p.y * gP.orthoY + gP.shiftY);
        return true;
    }
    float3 v = float3((p.x * gP.tanX + gP.shiftX) * zoom, (p.y * gP.tanY + gP.shiftY) * zoom, -1);
#if HAS_DOF
    float3 f = v * focus;
    float3 lo = float3(lens, 0);
    v = f - lo;
    o += X * lo.x + Y * lo.y;
#endif
    d = normalize(X * v.x + Y * v.y + Z * v.z);
    float zi = 1 / max(dot(d, -Z), 1e-6);
    tmin = gP.clipStart * zi; tmax = gP.clipEnd * zi;
    return true;
#endif
}
bool cameraRay(uint2 px, inout Rng rng, out float3 o, out float3 d, out float tmin, out float tmax)
{
    float2 offset = filterOffset(rng.next2()), lens = rng.next2(), at = 0;
    float time = 0;
#if HAS_CAMERA_MOTION
    time = rng.next();
#endif
#if HAS_DOF
    at = lensPoint(lens);
#endif
    return cameraRayAt(px, offset, at, time, o, d, tmin, tmax);
}

struct Path
{
    float3 thr;
    float3 radiance;
    uint bounce, diffuse, glossy, transmission, volume, transparent;
    uint ray;
    float misPdf;       // Density of the last sampled direction, 0 without MIS.
    float minPdf;       // Smallest density so far, for Filter Glossy.
    uint cell;          // Light selection cell of the last vertex.
    float3 lastP, lastN;
    bool lastTrans;     // The last vertex transmits light.
    bool last;          // Only emission is gathered from now on.
    float boost;        // Throughput in Cycles relative to thr, see rouletteGrowth().
#if HAS_MEDIA
    uint4 medium, behind;   // Mesh volumes around the ray, and on the other side of the current surface.
#endif
    float radius;           // Of the sphere at the current vertex, 0 for triangles.
    float lampT, lampLoss;  // Lamp inside a volume passed by the current ray and the light left behind it.
#if DENOISE
    float3 feature;         // Weight of the next surface in the albedo and normal passes, 0 when they are done.
    float3 albedo, normal;
    float plain;            // Share of the light that comes from rough surfaces seen directly.
#endif
    float clear;            // Share of the pixel that shows nothing.
    bool atCamera;          // Nothing but transparency so far, so that the film can become transparent.
#if HAS_LIGHT_LINKING
    uint receiver;          // Object of the last vertex.
#endif
#if HAS_SHADOW_CATCHER
    bool catcher;           // The camera sees a shadow catcher.
    float3 backdrop;         // The background it lies on, when the film is not transparent.
#endif
#if HAS_DISPERSION
    float wavelength; float3 spectral;
#endif
#if HAS_PORTAL
    uint portal;
#endif
#if PASS_DATA
    float depth, mist, indexOB, indexMA;
    float3 passNormal, passUv, position;
    bool seen;
#endif
#if PASS_HIT
    uint hitTri, hitObj; float2 hitBary;
#endif
#if PASS_CRYPTO
    float3 crypto; float matte;     // Numbers of the object, material and asset, and how much of the pixel they cover.
#endif
#if PASS_AO
    float ao;
#endif
#if NUM_AOVS > 0
    float4 aov[NUM_AOVS];
#endif
#if NUM_LIGHT_GROUPS > 0
    float3 groups[NUM_LIGHT_GROUPS];
#endif
#if PASS_LIGHT
    float3 emit, env, diff[2], gloss[2], trans[2], diffColor, glossColor, transColor;
    float3 volLight[2]; float shareV;
    float3 shareD, shareG, shareT;  // Of the first surface in the light that follows.
#endif
}

void gatherGroup(inout Path p, float3 v, uint group)
{
#if NUM_LIGHT_GROUPS > 0
    if (group < NUM_LIGHT_GROUPS) p.groups[group] += v;
#endif
}
// Adds light to the image and to the passes it belongs to.
void gather(inout Path p, float3 v, bool background, uint group)
{
    p.radiance += v;
    gatherGroup(p, v, group);
#if PASS_LIGHT
    if (p.bounce == 0) { if (background) p.env += v; else p.emit += v; return; }
    uint i = p.bounce == 1 ? 0 : 1;
    p.diff[i] += v * p.shareD; p.gloss[i] += v * p.shareG; p.trans[i] += v * p.shareT; p.volLight[i] += v * p.shareV;
#endif
}
// The same for light that a lamp sends to the current vertex, split by the lobes that reflect it.
void gatherDirect(inout Path p, float3 v, float3 diffuse, float3 glossy, bool behind)
{
    p.radiance += v;
#if PASS_LIGHT
    if (p.bounce > 0) { p.diff[1] += v * p.shareD; p.gloss[1] += v * p.shareG; p.trans[1] += v * p.shareT; p.volLight[1] += v * p.shareV; return; }
    float3 d = safeDiv(diffuse, diffuse + glossy), g = 1 - d;
    if (all(diffuse + glossy == 0)) { p.volLight[0] += v; return; }
    p.diff[0] += v * d;
    if (behind) p.trans[0] += v * g; else p.gloss[0] += v * g;
#endif
}

// Share of light reflected by the lobes of a surface, for the color passes.
void lobeColors(Bsdf b, out float3 diffuse, out float3 glossy, out float3 trans)
{
    diffuse = b.wd; glossy = trans = 0;
#if HAS_TRANSLUCENT
    diffuse += b.wt;
#endif
#if HAS_SHEEN
    diffuse += b.wh;
#endif
#if HAS_SSS
    diffuse += b.wb;
#endif
    if (b.pr > 0) {
        float mu = saturate(dot(b.V, b.Ns));
        if (any(b.wm > 0)) glossy += b.wm * fresnelMetal(b, mu);
        if (any(b.ws > 0)) glossy += b.ws * fresnelSpec(b, mu);
    }
#if HAS_GLASS
    if (b.pg > 0) {
        float3 R, T;
        glassFresnel(b, saturate(dot(b.V, b.Ngl)), R, T);
        glossy += b.wg * R; trans += b.wg * T;
    }
#endif
#if HAS_COAT
    if (b.pc > 0) { float ct; glossy += b.wc * fresnelDielectric(saturate(dot(b.V, b.Nc)), b.etaC, ct); }
#endif
#if HAS_EXTRA
    if (b.px > 0) { if (b.xt == X_VELVET || b.xt == X_TOON) diffuse += b.wx; else glossy += b.wx; }
#endif
}

// Finite, but not clamped: used for lamps, where lampShare() has already taken care of it.
float3 finite(float3 v) { return all(isfinite(v)) ? v : float3(0); }

// Albedo and normal for the denoiser, following film_write_denoising_features_surface() of Cycles:
// surfaces that are mostly mirrors or glass pass the task on to what they show.
void denoiseSurface(inout Path p, Bsdf b)
{
#if DENOISE
    if (all(p.feature == 0)) return;
    float3 diffuse = b.wd, specular = 0, N = b.Nd * b.pd;
    float total = b.pd, rough = b.pd;
#if HAS_TRANSLUCENT
    diffuse += b.wt; N += b.Nd * b.pt; total += b.pt; rough += b.pt;
#endif
#if HAS_SHEEN
    diffuse += b.wh; N += b.Nh * b.ph; total += b.ph; rough += b.ph;
#endif
#if HAS_SSS
    diffuse += b.wb; N += b.Nb * b.pb; total += b.pb; rough += b.pb;
#endif
    // The selection weight holds the average albedo of the other lobes, their color comes from the Fresnel term.
    if (b.pr > 0) {
        float mu = saturate(dot(b.V, b.Ns)), k = smoothstep(0, 0.15, sqrt(b.ax * b.ay));
        float3 c = 0;
        if (any(b.wm > 0)) c += b.wm * fresnelMetal(b, mu);
        if (any(b.ws > 0)) c += b.ws * fresnelSpec(b, mu);
        c *= safeDiv(b.pr, avg(c));
        diffuse += c * k; specular += c * (1 - k);
        N += b.Ns * b.pr; total += b.pr; rough += b.pr * k;
    }
#if HAS_GLASS
    if (b.pg > 0) {
        float ct, k = smoothstep(0, 0.15, b.ag), F = b.fresnelG == 2 ? 0 : fresnelDielectric(saturate(dot(b.V, b.Ngl)), b.etaG, ct);
        float3 c = b.wg * lerp(b.gT, b.gR, F);
        c *= safeDiv(b.pg, avg(c));
        diffuse += c * k; specular += c * (1 - k);
        N += b.Ngl * b.pg; total += b.pg; rough += b.pg * k;
    }
#endif
#if HAS_COAT
    if (b.pc > 0) {
        float k = smoothstep(0, 0.15, b.ac);
        float3 c = b.wc * safeDiv(b.pc, avg(b.wc));
        diffuse += c * k; specular += c * (1 - k);
        N += b.Nc * b.pc; total += b.pc; rough += b.pc * k;
    }
#endif
#if HAS_EXTRA
    if (b.px > 0) { diffuse += b.wx; N += b.Nx * b.px; total += b.px; rough += b.px; }
#endif
    if (!(total > 0)) { p.feature = 0; return; }
    float w = smoothstep(0, 0.5, rough / total);
    if (p.bounce == 0) p.plain *= w;
    p.albedo += diffuse * w * p.feature;
    p.normal += N / total * w * avg(p.feature);
    p.feature *= specular * (1 - w);
    if (maxc(p.feature) <= 1e-4) p.feature = 0;
#endif
}

// Emission counts as albedo, which keeps lamps and flames apart from what surrounds them.
void denoiseEmission(inout Path p, float3 light)
{
#if DENOISE
    p.albedo += p.feature * light;
#endif
}

uint p_receiver(Path p)
{
#if HAS_LIGHT_LINKING
    return p.receiver;
#else
    return NONE;
#endif
}
#if HAS_MEDIA
float3 shadowMedium(uint4 m, float3 o, float3 d, float t, inout uint h)
{
#if HAS_OPEN_MEDIA
    return openMedia(m, o, d, t, h);
#else
    return mediumTransmittance(m, o, d, t, h);
#endif
}
#endif

// Light arriving at a vertex. For surfaces b is used, for volumes the phase function.
void directLight(inout Path p, Bsdf b, float3 P, float3 V, VolCoef k, bool isVolume, inout Rng rng, inout uint h)
{
#if NUM_GROUPS > 0
    float pick = rng.next();
    float2 u = rng.next2();
    LightSample s;
    if (!sampleLight(P, pick, u, p.cell, h, s)) return;
    if (!receives(s.lightSets, p_receiver(p))) return;
    float3 f, lampThr = 0, lobeD = 0, lobeG = 0; float pdf;
    bool lamp = s.group < NUM_FORWARD_LIGHTS;
    if (isVolume) {
        pdf = phaseOf(k, dot(-V, s.L));
        f = (s.visibility & RAY_VOLUME) != 0 ? component(8, float3(pdf)) : float3(0);
#if HAS_PHASES
        f *= phaseWeight(k);
#endif
    }
    else {
        Eval e = evalBsdf(b, s.L, true);
        f = 0;
        if ((s.visibility & RAY_DIFFUSE) != 0) f += component(p.bounce == 0 ? 2 : p.bounce == 1 ? (p.ray == RAY_DIFFUSE ? 7 : 9) : 10, e.diffuse);
        if ((s.visibility & RAY_GLOSSY) != 0) f += component(p.bounce == 0 ? 3 : p.bounce == 1 ? (p.ray == RAY_DIFFUSE ? 6 : 9) : 10, e.glossy);
        pdf = e.pdf; lobeD = e.diffuse; lobeG = e.glossy;
        lampThr = pdf > 0 ? p.thr * p.boost * (e.diffuse + e.glossy) / pdf : float3(0);
    }
    float3 c = f * s.Le;
    if (s.mis) c *= misWeight(s.pdf, pdf, true);
    float m = maxc(abs(c * p.thr));
    if (!(m > 0)) return;
    float rr = 1;
#if LIGHT_THRESHOLD > 0
    if (!TRAINING && m < LIGHT_THRESHOLD_VALUE) {
        rr = m / LIGHT_THRESHOLD_VALUE;
        if (randHash(h) >= rr) return;
    }
#endif
    float3 o = P, vis = 1;
    if (!isVolume) o = offsetPoint(P, dot(s.L, b.Ng) > 0 ? b.Ng : -b.Ng, p.radius);
    if (s.shadow) {
        vis = traceShadow(o, s.L, s.dist, p.transparent, s.shadowSets, h);
#if NUM_VOLUMES > 0
        if (any(vis > 0)) vis *= shadowVolumes(o, s.L, s.dist, h);
#endif
#if HAS_MEDIA
        if (any(vis > 0)) vis *= shadowMedium(isVolume || dot(s.L, b.Ng) > 0 ? p.medium : p.behind, o, s.L, s.dist, h);
#endif
    }
    if (all(vis == 0)) return;
    c *= vis / rr;
    if (TRAINING) {
        float x = lum(c) * s.select;    // Contribution given this group.
        addTo((p.cell * NUM_GROUPS + s.group) * 4, x * x / s.select);
        addTo(s.group * 4, x * x / s.select * 1e-3);
    }
    if (lamp && s.mis && any(lampThr > 0)) c *= lampShare(s.group, p.cell, P, b.N, b.transmits(), p.bounce, s.L, s.dist, lampThr, s.Le * s.pdf, pdf, s.pdf / s.select);
    c = lamp && !isVolume && s.mis ? finite(c * p.thr) : clampSample(c * p.thr, p.bounce);
    gatherDirect(p, c, lobeD, lobeG, dot(s.L, b.Ng) < 0);
#if NUM_LIGHT_GROUPS > 0
    gatherGroup(p, c, s.lightGroup);
#endif
#endif
}

// Analytic lights hit by a sampled direction.
void forwardLights(inout Path p, float3 o, float3 d, float tmax, inout uint h)
{
#if NUM_FORWARD_LIGHTS > 0
    p.lampT = 1e30;
    if (p.bounce == 0) return;
    for (uint i = 0; i < NUM_FORWARD_LIGHTS; i++) {
        Light l = gLights[i];
        if ((l.flags & 4) == 0 || (l.visibility & p.ray) == 0 || !receives(l.lightSets, p_receiver(p))) continue;
        float t, pdf; float3 Le;
        if (!lightHit(l, o, d, t, Le, pdf) || t >= tmax) continue;
#if HAS_LIGHT_TREES
        Le *= lampShader(l, o, d, t, p.ray, h);
#endif
        float w = p.misPdf > 0 ? misWeight(p.misPdf, pdf * groupPdf(p.cell, i), false) : 1;
        float3 c = p.thr * Le * w;
        bool surface = p.ray != RAY_VOLUME && p.misPdf > 0;
        if (surface) c *= lampShare(i, p.cell, o, p.lastN, p.lastTrans, p.bounce - 1, d, t, p.thr * p.boost, Le, p.misPdf, pdf);
#if CYCLES_LOSS && NUM_VOLUMES > 0
        if (p.bounce > MIN_BOUNCES) {
            bool inside;
            float T = maxc(p.thr) * p.boost, up = rouletteGrowth(o, d, t, T, inside);
            if (inside && t < p.lampT) { p.lampT = t; p.lampLoss = min(sqrt(T * up), 1); }
        }
#endif
#if NUM_VOLUMES > 0
        if (t < tmax && any(c > 0)) c *= shadowVolumes(o, d, t, h);
#endif
#if HAS_MEDIA
        c *= shadowMedium(p.medium, o, d, t, h);
#endif
        gather(p, component(p.bounce == 1 ? 3 : 11, (surface ? finite(c) : clampSample(c, p.bounce - 1))), false, l.lightGroup);
    }
#endif
}

#if HAS_SSS
float3 hgPhaseSample(float3 d, float g, float2 u, out float pdf) { return samplePhase(d, g, u, pdf); }

// Nearest hit on one object only.
bool traceLocal(float3 o, float3 d, float tmax, uint obj, uint self, out Hit hit)
{
    RayDesc r;
    r.Origin = o; r.Direction = d; r.TMin = 0; r.TMax = tmax;
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> q;
    q.TraceRayInline(gScene, RAY_FLAG_FORCE_NON_OPAQUE, 0xff, r);
    while (q.Proceed()) {
#if HAS_BOXES
        if (q.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE) {
            uint i = triIndex(q.CandidateInstanceID(), 0, q.CandidatePrimitiveIndex());
            float t; float2 n;
            if (instanceObj(q.CandidateInstanceID(), i) == obj && hitBox(i, q.CandidateObjectRayOrigin(), q.CandidateObjectRayDirection(), 0, q.CommittedRayT(), t, n)) q.CommitProceduralPrimitiveHit(t);
            continue;
        }
#endif
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint tri = triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex());
        if (tri != self && instanceObj(q.CandidateInstanceID(), tri) == obj) q.CommitNonOpaqueTriangleHit();
    }
    hit = {};
    if (q.CommittedStatus() == COMMITTED_NOTHING) return false;
    hit.t = q.CommittedRayT();
    hit.tri = triIndex(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex());
    hit.obj = obj;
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

float remapPoly(float g, float a0, float a1, float a2, float a3, float a4, float a5, float a6, float a7)
{
    return a0 + g * (a1 + g * (a2 + g * (a3 + g * (a4 + g * (a5 + g * (a6 + g * a7))))));
}

void sssCoefficients(Bsdf b, float g, inout float3 thr, out float3 sigmaT, out float3 alpha)
{
    float3 A = b.sssAlbedo;
    if (b.sssMode == 6 || g < 0) {
        float3 s2 = sqr(4.20863 * A - sqrt(9.59217 + 41.6808 * A + 17.7126 * A * A) + 4.09712);
        alpha = clamp((1 - s2) / (1 - g * s2), 0, 0.999999);
        sigmaT = 1 / max(b.sssRadius, 1e-16);
    } else {
        float a = remapPoly(g, 1.8260523782, -1.28451056436, -1.79904629312, 9.19393289202, -22.8215585862, 32.0234874259, -23.6264803333, 7.21067002658);
        float B = 4.98511194385 + 0.127355959438 * exp(remapPoly(g, 0, 31.1491581433, -201.847017512, 841.576016723, -2018.09288505, 2731.71560286, -1935.41424244, 559.009054474));
        float C = remapPoly(g, 1.09686102424, -0.394704063468, 1.05258115941, -8.83963712726, 28.8643230661, -46.8802913581, 38.5402837518, -12.7181042538);
        float D = remapPoly(g, 0.496310210422, 0.360146581622, -2.15139309747, 17.8896899217, -55.2984010333, 82.065982243, -58.5106008578, 15.8478295021);
        float E = 4.23190299701 + 0.00310603949088 * exp(remapPoly(g, 0, 76.7316253952, -594.356773233, 2448.8834203, -5576.68528998, 7116.60171912, -4763.54467887, 1303.5318055));
        float F = remapPoly(g, 2.40602999408, -2.51814844609, 9.18494908356, -79.2191708682, 259.082868209, -403.613804597, 302.85712436, -87.4370473567);
        float3 bl = pow(A, 0.25);
        alpha = clamp((1 - bl) * a * pow(atan(B * A), C) + bl * D * pow(atan(E * A), F), 0, 0.999999);
        sigmaT = 1 / max(b.sssRadius, 1e-16) / (1 - g);
    }
    thr = safeDiv(thr, A);
    float3 k = select(alpha < 0.2, alpha / 0.2, float3(1));
    thr *= k;
    alpha = max(alpha, 0.2);
}

float3 walkPdf(float3 st, float t, bool hit) { float3 T = exp(-st * t); return hit ? T : st * T; }
float dwivediPdf(float v, float lg, float c) { return 1 / ((v - c) * lg); }

// Random walk below the surface. Returns the exit point as a hit.
bool subsurface(Bsdf b, float3 P, float radius, uint obj, uint tri, inout float3 thr, inout uint h, out Hit exitHit, out float3 exitDir)
{
    exitHit = {}; exitDir = 0;
    float2 u = float2(randHash(h), randHash(h));
    float3 D;
    bool diffuseEntry = false;
    if (b.sssMode == 5) {
        if (u.x < 0.5) { u.x *= 2; D = sampleCosine(-b.Nb, u); diffuseEntry = true; }
        else u.x = 2 * u.x - 1;
    }
    if (!diffuseEntry) {
        float ni = dot(b.Nb, b.V);
        if (ni <= 0) return false;
        float3 X, Y;
        basis(b.Nb, X, Y);
        float3 l = sampleVndf(float3(dot(X, b.V), dot(Y, b.V), ni), b.sssAlpha, b.sssAlpha, u);
        float3 H = X * l.x + Y * l.y + b.Nb * l.z;
        float hi = dot(H, b.V), eta = 1 / b.sssIor;
        float arg = 1 - eta * eta * (1 - hi * hi);
        D = normalize(-(eta * b.V) + (eta * hi - max(sqrt(max(arg, 0)), 1e-7)) * H);
    }
    if (dot(b.Ng, D) >= 0) return false;

    float g = b.sssAniso;
    float3 sigmaT, alpha;
    sssCoefficients(b, g, thr, sigmaT, alpha);
    float3 sigmaS = sigmaT * alpha;
    float am = maxc(alpha);
    float len = 1 / sqrt(1 - pow(am, 2.44294 - 0.0215813 * am + 0.578637 / am));
    if (len == 1) return false;
    float lg = log((len + 1) / (len - 1));
    float3 start = P, N = b.N;
    float3 o = offsetPoint(P, -b.Ng, radius);
    bool hit = false, opposite = false;
    float oppositeDist = 0;
    float guidedFrac = 1 - max(0.5, pow(abs(g), 0.125));
    float3 sS = sigmaS, sT = sigmaT;
    for (uint i = 0; i < 256; i++) {
        if (i == 10) { sS = sigmaS * (1 - g); sT = sigmaT - sigmaS + sS; g = 0; guidedFrac = 0.75; }
        float3 w = alpha * thr;
        float ws = w.x + w.y + w.z;
        float3 cp = ws > 0 ? w / ws : float3(1.0 / 3.0);
        float r = randHash(h);
        uint ch = r < cp.x ? 0 : r < cp.x + cp.y ? 1 : 2;
        float st = sT[ch];
        float back = 0, ff = 0, fs = 1, bf = 0, bs = 1;
        if (i > 0) {
            bool guided = randHash(h) < guidedFrac, gb = false;
            if (opposite) {
                float x = clamp(dot(o - start, -N), 0, oppositeDist);
                back = 1 / (1 + exp((oppositeDist - 2 * x) / len));
                gb = randHash(h) < back;
            }
            float2 q = float2(randHash(h), randHash(h));
            float c, hp;
            if (guided) {
                c = len - (len + 1) * exp(-q.x * lg);
                if (gb) c = -c;
                float3 X, Y;
                basis(N, X, Y);
                float s = safeSqrt(1 - c * c), phi = TWO_PI * q.y;
                float3 nd = normalize(X * (s * cos(phi)) + Y * (s * sin(phi)) + N * c);
                hp = phaseHg(dot(D, nd), g);
                D = nd;
            } else { D = hgPhaseSample(D, g, q, hp); c = dot(D, N); }
            ff = INV_PI * 0.5 * dwivediPdf(len, lg, c) / hp;
            bf = INV_PI * 0.5 * dwivediPdf(len, lg, -c) / hp;
            fs = 1 - c / len;
            bs = 1 + c / len;
            if (guided) st *= gb ? bs : fs;
        }
        float t = -log(1 - randHash(h)) / st;
        float tmax = i == 0 ? max(t, 10 / minc(sT)) : t;
        Hit lh;
        hit = traceLocal(o, D, tmax, obj, i == 0 ? tri : NONE, lh);
        if (i == 0) {
            if (hit) { opposite = true; oppositeDist = dot(o + lh.t * D - start, -N); }
            hit = hit && lh.t < t;
        }
        if (hit) { t = lh.t; exitHit = lh; }
        o += D * t;
        float3 Tr = exp(-sT * t);
        float3 pdf = walkPdf(sT, t, hit);
        if (i > 0) {
            float3 gp = walkPdf(fs * sT, t, hit) * ff;
            if (opposite) gp = lerp(gp, walkPdf(bs * sT, t, hit) * bf, back);
            pdf = lerp(pdf, gp, guidedFrac);
        }
        thr *= (hit ? Tr : sS * Tr) / dot(cp, pdf);
        if (hit) break;
        if (maxc(thr) < 1e-6) break;
    }
    exitDir = -D;
    return hit && all(isfinite(thr));
}
#endif

#if HAS_BURLEY
// Subsurface scattering by a profile around the point. After subsurface_disk.h of Cycles.
static const float BURLEY_TRUNCATE = 16, BURLEY_CDF = 0.9963790093708328;
float3 burleyProfile(float3 d, float r)
{
    float3 e = exp(-r / (3 * max(d, 1e-20)));
    return select(r > 0 && d > 0 && r < BURLEY_TRUNCATE * d, (e * e * e + e) / (4 * max(d, 1e-20)) / BURLEY_CDF, float3(0));
}
bool subsurfaceDisk(Bsdf b, float3 P, uint obj, inout float3 thr, inout uint h, out Hit exitHit, out float3 exitDir)
{
    exitHit = {}; exitDir = 0;
    float2 u = float2(randHash(h), randHash(h));
    float3 N = b.Ng, T, B, pick = float3(0.5, 0.25, 0.25), t;
    basis(N, T, B);
    if (u.y < 0.5) u.y *= 2;
    else if (u.y < 0.75) { t = N; N = T; T = t; pick = float3(0.25, 0.5, 0.25); u.y = (u.y - 0.5) * 4; }
    else { t = N; N = B; B = t; pick = float3(0.25, 0.25, 0.5); u.y = (u.y - 0.75) * 4; }
    float3 d = b.sssRadius;
    float n = float(d.x > 0) + float(d.y > 0) + float(d.z > 0), x = u.x * n, size = 0, sum = 0;
    for (uint i = 0; i < 3; i++) {
        if (d[i] <= 0) continue;
        if (x < sum + 1) { x -= sum; size = d[i]; break; }
        sum += 1;
    }
    if (size <= 0) return false;
    float y = 2 - 2 * x * BURLEY_CDF, r = clamp(-3 * log(2 * sinh(log(y + sqrt(y * y + 1)) / 3)), 0, BURLEY_TRUNCATE) * size;
    float height = safeSqrt(sqr(BURLEY_TRUNCATE * size) - r * r), phi = TWO_PI * u.y;
    float pdf = dot(burleyProfile(d, r), 1) / n;
    float3 o = P + N * height + T * (r * cos(phi)) + B * (r * sin(phi));
    float left = 2 * height, total = 0;
    float3 weight = 0;
    uint self = NONE;
    for (uint i = 0; i < 4 && pdf > 0; i++) {
        Hit g;
        if (!traceLocal(o, -N, left, obj, self, g)) break;
        o -= N * g.t; left -= g.t; self = g.tri;
        Ctx c = surfaceContext(gTris[g.tri], g.tri, g.obj, g.bary, -N);
        float3 q = pick * abs(float3(dot(N, c.Ng), dot(T, c.Ng), dot(B, c.Ng)));
        float3 w = burleyProfile(d, length(c.P - P)) * (q.x / max(dot(q, q), 1e-20) / pdf);
        float a = avg(w);
        total += a;
        // One hit is kept, picked by its weight.
        if (a > 0 && randHash(h) * total < a) { exitHit = g; weight = w / a; exitDir = N; }
    }
    if (!(total > 0)) return false;
    thr *= weight * total;
    return all(isfinite(thr));
}
#endif

Path tracePath(uint2 px, uint sample)
{
    Rng rng = Rng.create(px, sample, gP.seed);
    uint h = hash(rng.seed, sample * 0x9e3779b9u + 1);
    float3 o, d;
    float tmin, tmax;
    Path p = {};
    p.atCamera = true;
    if (!cameraRay(px, rng, o, d, tmin, tmax)) { p.clear = 1; return p; }
    p.thr = 1;
#if HAS_LIGHT_LINKING
    p.receiver = NONE;
#endif
#if HAS_DISPERSION
    {
        float r = 0.9707633294863183 * randHash(h) + 0.021659159132699574;
        float pdf = 21.71348444564851 * r * (1 - r) * (0.78 - 0.38) / 0.9707633294863183;
        p.wavelength = clamp(-log(1 / r - 1) / 21.71348444564851 + 0.5554867905834258, 0.38, 0.78);
        float x = (p.wavelength * 1000 - 380) / 5;
        uint i = min(uint(x), 79);
        float4 s = lerp(gRamps[SPECTRAL_TABLE + i], gRamps[SPECTRAL_TABLE + i + 1], x - i);
        p.spectral = float3(3.2404542 * s.x - 1.5371385 * s.y - 0.4985314 * s.z, -0.9692660 * s.x + 1.8760108 * s.y + 0.0415560 * s.z,
                            0.0556434 * s.x - 0.2040259 * s.y + 1.0572252 * s.z) * s.w / pdf;
    }
#endif
#if DENOISE
    p.feature = 1; p.plain = 1;
#endif
    p.ray = RAY_CAMERA;
    p.minPdf = 3e38;
    p.boost = 1;
    p.lampT = 1e30;
#if HAS_MEDIA
    p.medium = uint4(gP.medium, NONE, NONE, NONE);
#endif

    for (uint iter = 0; iter < MAX_ITERATIONS; iter++) {
        Hit hit;
#if AO_BOUNCES > 0
        // Fast global illumination: short rays stand for all light that is left, and see the background past their end.
        bool ambient = int(p.bounce) - int(p.transmission) - (p.glossy > 0 ? 1 : 0) + 1 > AO_BOUNCES;
        if (ambient) { p.last = true; tmax = min(tmax, AO_DISTANCE); }
#endif
        bool found = traceClosest(o, d, tmin, tmax, p.ray, h, p.transparent, hit);
#if SER
        // Threads that run the same material next continue together.
        if (gP.reorder != 0) ReorderThread(found ? gMaterials[gTris[hit.tri].mat & 0xffff].shader + 1 : 0, SER_BITS);
#endif
        forwardLights(p, o, d, found ? hit.t : 1e30, h);

#if NUM_VOLUMES > 0 || HAS_MEDIA
        {
            float vt = found ? hit.t : 1e20;
            VolCoef k = {};
            float3 em = 0;
            bool scatter = false;
            float3 before = p.thr;
#if NUM_VOLUMES > 0
#if CHEAP_VOLUMES
            // Mirrors and clear glass still show them in full detail.
            if (p.ray != RAY_CAMERA && p.minPdf < 100) scatter = coarseTrack(o, d, vt, p.ray, p.thr, em, k, h);
            else
#endif
            scatter = volumeTrack(o, d, vt, p.ray, p.thr, em, k, h);
#endif
#if HAS_MEDIA
            // The volumes inside meshes up to there. A collision in them comes first.
            if (inMedium(p.medium)) {
                VolCoef m;
                float3 left = safeDiv(p.thr, before);
                p.thr = before;
                if (mediumTrack(p.medium, o, d, vt, p.ray, false, p.thr, em, m, h)) { k = m; scatter = true; }
                else p.thr *= left;
            }
#endif
            if (any(em > 0)) {
                float3 e = clampSample(em, max(p.bounce, 1) - 1);
                gather(p, component(p.bounce == 0 ? 0 : p.bounce == 1 ? 5 : 11, e), false, VOLUME_LIGHT_GROUP);
#if TEMPORAL
                if (p.bounce == 0) p.plain = 0;     // Smoke and fire change shape.
#endif
                denoiseEmission(p, e);
            }
#if CYCLES_LOSS
            if (p.bounce > MIN_BOUNCES) {
                bool inside;
                p.boost *= rouletteGrowth(o, d, vt, maxc(p.thr) * p.boost, inside);
                if (scatter) p.boost /= min(sqrt(maxc(p.thr) * p.boost), 1);
                if (vt > p.lampT) { p.thr *= p.lampLoss; p.boost /= p.lampLoss; }
            }
#endif
            if (scatter) {
                if (p.last || maxc(p.thr) <= 0) break;
                float3 P = o + d * vt;
#if DENOISE
                if (any(p.feature > 0)) {
                    p.albedo += p.feature * k.s / max(maxc(k.s + k.a), 1e-20);
                    p.normal += normalize(gP.camToWorld[2].xyz);    // Towards the camera.
                    p.feature = 0;
                }
                if (p.bounce == 0) p.plain = 0;
#endif
                p.cell = lightCell(P, d, true, gLearning);
                Bsdf none = {};
                p.volume++; p.radius = 0;
#if HAS_LIGHT_LINKING
                p.receiver = NONE;
#endif
#if PASS_LIGHT
                if (p.bounce == 0) { p.shareD = p.shareG = p.shareT = 0; p.shareV = 1; }
#endif
                directLight(p, none, P, -d, k, true, rng, h);
                float pdf;
                float3 L = samplePhaseOf(k, d, rng.next2(), pdf);
#if HAS_PHASES
                p.thr *= phaseWeight(k);
#endif
                p.atCamera = false;
                p.bounce++;
                p.misPdf = pdf; p.minPdf = min(p.minPdf, pdf); p.ray = RAY_VOLUME; p.lastP = P;
                if (p.bounce > MAX_BOUNCES || p.volume > MAX_VOLUME) p.last = true;
                o = P; d = L; tmin = 0; tmax = 1e20;
                continue;
            }
        }
#endif
        if (!found) {
            if (FILM_TRANSPARENT && p.atCamera) { p.clear += avg(p.thr); break; }
            float3 bg = evalBackground(d, p.ray, h);
#if AO_BOUNCES > 0
            if (ambient) bg *= AO_FACTOR;
#endif
#if HAS_WORLD_LIGHT
            if (p.misPdf > 0) bg *= misWeight(p.misPdf, worldPdf(d) * groupPdf(p.cell, NUM_FORWARD_LIGHTS), false);
#endif
            bg = clampSample(p.thr * bg, max(p.bounce, 1) - 1);
            gather(p, component(11, bg), true, WORLD_LIGHT_GROUP);
            denoiseEmission(p, bg);
            break;
        }

        Tri tri = gTris[hit.tri];
        Ctx c = surfaceContext(tri, hit.tri, hit.obj, hit.bary, d);
        c.ray = p.ray | (p.misPdf > 1e5 ? RAY_SINGULAR : 0); c.rayLength = hit.t;
#if HAS_DISPERSION
        c.wavelength = p.wavelength; c.spectral = p.spectral;
#endif
#if HAS_PORTAL
        c.portalDepth = p.portal;
#endif
        c.depth = p.bounce; c.diffuseDepth = p.diffuse; c.glossyDepth = p.glossy; c.transmissionDepth = p.transmission; c.transparentDepth = p.transparent;
        uint matId = tri.mat & 0xffff;
        Material mat = gMaterials[matId];
        p.radius = c.radius;
#if HAS_MEDIA
        p.behind = p.medium;
        if (isFilled(mat) && p.radius == 0) crossMedium(p.behind, hit.obj, matId, c.backfacing);
#endif

#if HAS_ALPHA_SHADING
        if ((mat.flags & 8) != 0) {     // Colored or additive transparency is resolved here.
            float4 op = evalOpacity(matId, c, h);
            float T = maxc(op.xyz), sum = T + op.w;
            if (T > 0 && randHash(h) * sum < T) {
                p.thr *= op.xyz * (sum / T);
#if DENOISE
                p.feature *= op.xyz * (sum / T);
#endif
#if HAS_MEDIA
                bool only = op.w == 0 && all(op.xyz == 1) && isFilled(mat);     // Just the border of a volume.
#else
                bool only = false;
#endif
                if (!only && ++p.transparent > MAX_TRANSPARENT) break;
                o = offsetPoint(c.P, -c.Ng, p.radius); tmin = 0;
#if HAS_MEDIA
                p.medium = p.behind;
#endif
                tmax = p.bounce == 0 ? tmax - hit.t : 1e20;
                continue;
            }
            p.thr *= sum;
        }
#endif
        if (p.transparent > MAX_TRANSPARENT) break;

#if HAS_SHADOW_CATCHER
        if (p.atCamera && !p.catcher && (gObjects[hit.obj].flags & 2) != 0) {
            p.catcher = true; p.radiance = 0; p.atCamera = false;
#if CATCHER_BACKGROUND
            if (!gCatcherOnly) p.backdrop = p.thr * evalBackground(d, p.ray, h);
#endif
        }
#endif
#if HAS_HOLDOUT
        if ((gObjects[hit.obj].flags & 1) != 0) { if (FILM_TRANSPARENT && p.atCamera) p.clear += avg(p.thr); break; }
#endif
        Bsdf b = {};
        evalSurface(matId, c, b, h);
#if HAS_HOLDOUT
        if (b.holdout) { if (FILM_TRANSPARENT && p.atCamera) p.clear += avg(p.thr); break; }
#endif
#if HAS_DISPERSION
#endif
#if HAS_LIGHT_LINKING
        uint before = p.receiver;
        p.receiver = hit.obj;
#endif
#if PASS_AO
        if (p.bounce == 0) p.ao = occlusion(c, c.N, AO_DISTANCE, 1, false, false, h) * avg(p.thr);
#endif
#if PASS_DATA
        if ((p.bounce == 0 || p.atCamera) && !p.seen) {
            p.seen = true;
#if PASS_HIT
            p.hitTri = hit.tri; p.hitObj = hit.obj; p.hitBary = hit.bary;
#endif
#if PASS_CRYPTO
            p.crypto = float3(gObjects[hit.obj].cryptoObject, MATERIAL_CRYPTO(matId), gObjects[hit.obj].cryptoAsset);
            p.matte = avg(p.thr);
#endif
#if NUM_AOVS > 0
            evalAov(matId, c, p.aov, h);
#endif
            p.position = c.P;
#if PANORAMA >= 0
            p.depth = length(c.P - gP.camToWorld[3].xyz);
#else
            p.depth = dot(c.P - gP.camToWorld[3].xyz, -gP.camToWorld[2].xyz);
#endif
            p.indexOB = gObjects[hit.obj].passIndex;
            p.indexMA = MATERIAL_INDEX(matId);
            p.passNormal = c.N;
            p.passUv = float3(c.uv, 1);
            float m = gP.mistDepth > 0 ? saturate((length(c.P - gP.camToWorld[3].xyz) - gP.mistStart) / gP.mistDepth) : 1;
            p.mist = 1 - pow(m, MIST_FALLOFF);
        }
#endif
#if PASS_LIGHT
        if (p.bounce == 0) {
            float3 x, y, z;
            lobeColors(b, x, y, z);
            p.diffColor += p.thr * x; p.glossColor += p.thr * y; p.transColor += p.thr * z;
        }
#endif

        if ((mat.flags & MAT_EMISSIVE) != 0 && any(b.emission > 0)) {
            float w = 1;
#if NUM_GROUPS > 0
            if (p.misPdf > 0 && tri.light != NONE) {
                Emitter e = gEmitters[tri.light];
                float3 cr = cross(tri.e1, tri.e2);
#if HAS_INSTANCES
                if ((tri.mat & PRIM_LOCAL) != 0) cr = cross(toWorldDir(hit.obj, tri.e1), toWorldDir(hit.obj, tri.e2));
#endif
                float3 v = c.P - p.lastP;
                float lp = dot(v, v) / max(abs(dot(d, c.Ng)) * 0.5 * length(cr), 1e-20) * e.pdf * groupPdf(p.cell, e.group);
                w = misWeight(p.misPdf, lp, false);
            }
#endif
#if HAS_LIGHT_LINKING
            if (p.bounce > 0 && !receives(gObjects[hit.obj].lightSets, before)) w = 0;
#endif
            float3 e = clampSample(p.thr * b.emission * w, max(p.bounce, 1) - 1);
            gather(p, component(p.bounce == 0 ? 1 : p.bounce == 1 ? 4 : 11, e), false, gObjects[hit.obj].lightGroup);
            denoiseEmission(p, e);
        }
        denoiseSurface(p, b);
        if (p.last) break;

        // Russian roulette.
        if (p.bounce > MIN_BOUNCES) {
            float q = min(sqrt(maxc(p.thr)), 1);
            p.boost *= q / min(sqrt(maxc(p.thr) * p.boost), 1);
            if (rng.next() >= q) break;
            p.thr /= q;
        }
        if (p.minPdf < 1e37 && FILTER_GLOSSY > 0) {
            float bp = FILTER_GLOSSY * p.minPdf;
            if (bp < 1) blurBsdf(b, sqrt(1 - bp) * 0.5);
        }

        bool handled = false;
        // The second pass shades the point where subsurface light leaves. The breaks below need this loop.
        for (uint pass = 0; pass < (HAS_SSS ? 2 : 1); pass++) {
            if (b.totalP() <= 0) break;
            p.cell = lightCell(c.P, b.N, false, gLearning);
            VolCoef none = {};
            directLight(p, b, c.P, c.I, none, false, rng, h);
#if AO_ADD
            {
                float3 x, y, z;
                lobeColors(b, x, y, z);
                if (any(x > 0)) gatherDirect(p, p.thr * x * (AO_FACTOR * occlusion(c, c.N, AO_DISTANCE, 1, false, false, h)), 1, 0, false);
            }
#endif

            float pick = rng.next();
            Sampled s = sampleBsdf(b, pick, rng.next2());
            if (s.lobe == 0) break;
#if HAS_SSS
            if (s.lobe == LOBE_SSS) {
                p.thr *= s.weight;
                Hit eh; float3 ed;
#if HAS_BURLEY
                if (b.sssMode == 3) { if (!subsurfaceDisk(b, c.P, hit.obj, p.thr, h, eh, ed)) break; } else
#endif
                if (!subsurface(b, c.P, c.radius, hit.obj, hit.tri, p.thr, h, eh, ed)) break;
                tri = gTris[eh.tri];
                Ctx e = surfaceContext(tri, eh.tri, eh.obj, eh.bary, -ed);
                e.ray = p.ray;
                Bsdf x = {};
                evalSurface(tri.mat & 0xffff, e, x, h);
                float3 N = x.pb > 0 ? x.Nb : e.N;
                Bsdf leaving = {};
                leaving.reset(e);
                leaving.bumpCorrection = x.bumpCorrection;
                leaving.Nd = N; leaving.wd = 1; leaving.pd = 1;
                b = leaving;
                c = e;
                p.radius = c.radius;
#if HAS_MEDIA
                p.behind = p.medium;
#endif
                continue;
            }
#endif
#if HAS_PORTAL
            if (s.lobe == LOBE_PORTAL) {
                // The light goes on somewhere else, as if the surface was transparent.
                p.thr *= s.weight;
                p.portal++;
                if (++p.transparent > MAX_TRANSPARENT || all(s.L == 0)) break;
                o = b.portalP; d = normalize(s.L); tmin = 1e-4; tmax = 1e20;
                p.misPdf = 0; p.lastP = o;
                handled = true;
                break;
            }
#endif
#if PASS_LIGHT
            if (p.bounce == 0) {
                Eval e = {};
                if ((s.lobe & LOBE_SINGULAR) == 0) e = evalBsdf(b, s.L, false);
                float3 sum = e.diffuse + e.glossy;
                p.shareD = all(sum == 0) ? float3((s.lobe & LOBE_DIFFUSE) != 0 ? 1 : 0) : safeDiv(e.diffuse, sum);
                bool behind = dot(s.L, b.Ng) < 0;
                p.shareG = behind ? float3(0) : 1 - p.shareD;
                p.shareT = behind ? 1 - p.shareD : float3(0);
            }
#endif
#if HAS_GLASS && TRANSPARENT_GLASS
            // Clear glass shows the transparent film behind it.
            p.atCamera = p.atCamera && (s.lobe & LOBE_GLASS) != 0 && (s.lobe & LOBE_TRANSMIT) != 0 && b.ag <= TRANSPARENT_GLASS_ALPHA;
#else
            p.atCamera = false;
#endif
            p.thr *= s.weight;
#if HAS_DISPERSION
            if (b.dispersive && (s.lobe & LOBE_GLASS) != 0) p.spectral = 1;    // The weight holds the color now.
#endif
            p.bounce++;
            p.misPdf = s.pdf;
            p.minPdf = min(p.minPdf, s.pdf);
            if ((s.lobe & LOBE_TRANSMIT) != 0) { p.transmission++; p.ray = RAY_TRANSMISSION; }
            else if ((s.lobe & LOBE_DIFFUSE) != 0) { p.diffuse++; p.ray = RAY_DIFFUSE; }
            else { p.glossy++; p.ray = RAY_GLOSSY; }
            if (p.bounce > MAX_BOUNCES || p.diffuse > MAX_DIFFUSE || p.glossy > MAX_GLOSSY || p.transmission > MAX_TRANSMISSION) p.last = true;
            o = offsetPoint(c.P, dot(s.L, c.Ng) > 0 ? c.Ng : -c.Ng, p.radius);
#if HAS_MEDIA
            if (dot(s.L, c.Ng) < 0) p.medium = p.behind;
#endif
            p.lastP = c.P; p.lastN = c.N; p.lastTrans = b.transmits();
            d = s.L; tmin = 0; tmax = 1e20;
            handled = true;
            break;
        }
        if (!handled || maxc(p.thr) <= 0 || any(!isfinite(p.thr))) break;
    }
    return p;
}

void renderPixel(uint2 px)
{
    float3 sum = 0, half = 0, albedo = 0, normal = 0;
    float plain = 0;
#if PASS_STRIDE > 0
    uint index = px.y * gP.size.x + px.x;
    float4 pass[PASS_SUMS];
    for (uint k = 0; k < PASS_SUMS; k++) pass[k] = 0;
#endif
    for (uint i = 0; i < gP.sampleCount; i++) {
        uint sample = gP.firstSample + i;
        gCatcherOnly = false;
        Path p = tracePath(px, sample);
        float3 v = p.radiance;
#if HAS_SHADOW_CATCHER
        // The share of light that the other objects leave on a shadow catcher becomes transparency.
        if (p.catcher) {
            gCatcherOnly = true;
            Path q = tracePath(px, sample);
            pass[PASS_CATCHER] += float4(v, 1);
            pass[PASS_CATCHER + 1].xyz += q.radiance;
#if CATCHER_BACKGROUND
            pass[PASS_CATCHER + 2].xyz += finite(p.backdrop);
#endif
            v = 0;
        }
#endif
        sum += v;
#if DENOISE
        albedo += finite(p.albedo); normal += finite(p.normal); plain += p.plain;
#endif
#if PASS_STRIDE > 0
        pass[0].x += p.clear;
#endif
#if PASS_DATA
        pass[0].y += p.mist;
        if (sample == 0) { pass[0].z = p.seen ? p.depth : 1e10; pass[0].w = p.indexOB; pass[1].w = p.indexMA; pass[3].xyz = p.position; }
        pass[1].xyz += p.passNormal; pass[2].xyz += p.passUv;
#endif
#if PASS_LIGHT
        pass[PASS_LIGHT_AT].xyz += p.emit; pass[PASS_LIGHT_AT + 1].xyz += p.env;
        pass[PASS_LIGHT_AT + 2].xyz += p.diff[0]; pass[PASS_LIGHT_AT + 3].xyz += p.diff[1]; pass[PASS_LIGHT_AT + 4].xyz += p.diffColor;
        pass[PASS_LIGHT_AT + 5].xyz += p.gloss[0]; pass[PASS_LIGHT_AT + 6].xyz += p.gloss[1]; pass[PASS_LIGHT_AT + 7].xyz += p.glossColor;
        pass[PASS_LIGHT_AT + 8].xyz += p.trans[0]; pass[PASS_LIGHT_AT + 9].xyz += p.trans[1]; pass[PASS_LIGHT_AT + 10].xyz += p.transColor;
#endif
#if PASS_LIGHT
        pass[PASS_LIGHT_AT + 11].xyz += p.volLight[0]; pass[PASS_LIGHT_AT + 12].xyz += p.volLight[1];
#endif
#if PASS_HIT
        // Whole numbers up to 24 bits are exact.
        if (sample == 0 && p.seen) {
            pass[PASS_HIT_AT] = float4(p.hitTri & 0xffff, p.hitTri >> 16, p.hitBary);
            pass[PASS_HIT_AT + 1] = float4(p.hitObj & 0xffff, p.hitObj >> 16, 1, 0);
        }
#endif
#if PASS_AO
        pass[PASS_AO_AT].x += p.ao;
#endif
#if NUM_AOVS > 0
        for (uint k = 0; k < NUM_AOVS; k++) pass[PASS_AOV_AT + k] += p.aov[k];
#endif
#if NUM_LIGHT_GROUPS > 0
        for (uint k = 0; k < NUM_LIGHT_GROUPS; k++) pass[PASS_GROUP_AT + k].xyz += p.groups[k];
#endif
#if PASS_CRYPTO
        if (p.matte > 0) {
            for (uint t = 0; t < 3; t++) {
                if ((PASS_CRYPTO >> t & 1) == 0) continue;
                uint first = index * PASS_STRIDE + PASS_SUMS + countbits(PASS_CRYPTO & ((1u << t) - 1)) * CRYPTO_DEPTH;
                // Two numbers and their weights in each value. What finds no place goes to the last one.
                for (uint s = 0; s < CRYPTO_DEPTH * 2; s++) {
                    float4 v = gPass[first + s / 2];
                    float2 e = (s & 1) != 0 ? v.zw : v.xy;
                    if (e.x != 0 && e.x != p.crypto[t] && s + 1 < CRYPTO_DEPTH * 2) continue;
                    if (e.x == 0) e.x = p.crypto[t];
                    e.y += p.matte;
                    if ((s & 1) != 0) v.zw = e; else v.xy = e;
                    gPass[first + s / 2] = v;
                    break;
                }
            }
        }
#endif
        // Splits the samples into two well distributed halves, like Cycles.
        if ((countbits(sample & 0xaaaaaaaau) & 1) != 0) half += v;
    }
#if PASS_STRIDE == 0
    uint index = px.y * gP.size.x + px.x;
#endif
    gAccum[index] += float4(sum, gP.sampleCount);
#if ADAPTIVE || TEMPORAL
    gAccum[index + gP.size.x * gP.size.y].xyz += half;
#endif
#if PASS_STRIDE > 0
    for (uint k = 0; k < PASS_SUMS; k++) gPass[index * PASS_STRIDE + k] += pass[k];
#endif
#if DENOISE
    float3x3 cam = float3x3(normalize(gP.camToWorld[0].xyz), normalize(gP.camToWorld[1].xyz), -normalize(gP.camToWorld[2].xyz));
    gAux[index * 2] += float4(albedo, plain);
    gAux[index * 2 + 1].xyz += mul(cam, normal);
#endif
}

// Pixel of a thread, either from the image or from the list of unfinished pixels.
bool threadPixel(uint2 id, out uint2 px)
{
    px = id + uint2(0, gP.rowBegin);
#if ADAPTIVE
    if (gP.listed != 0) {
        uint i = (id.y / 4 * ((gP.size.x + 7) / 8) + id.x / 8) * 32 + (id.y % 4) * 8 + id.x % 8;
        if (i >= gActive[0]) return false;
        uint index = gActive[1 + i];
        px = uint2(index % gP.size.x, index / gP.size.x);
    }
#endif
    return px.x < gP.size.x && px.y < gP.rowEnd;
}

#if SER
[shader("raygeneration")]
void rgMain()
{
    uint2 px;
    if (!threadPixel(DispatchRaysIndex().xy, px)) return;
    gLearning = false;
    renderPixel(px);
}
#else
[shader("compute")] [numthreads(8, 4, 1)]
void csMain(uint3 id : SV_DispatchThreadID)
{
    uint2 px;
    if (!threadPixel(id.xy, px)) return;
    gLearning = false;
    renderPixel(px);
}

[shader("compute")] [numthreads(8, 4, 1)]
void csMainLearn(uint3 id : SV_DispatchThreadID)
{
    uint2 px;
    if (!threadPixel(id.xy, px)) return;
    gLearning = true;
    renderPixel(px);
}
#endif

// What the center of each pixel sees, for temporal denoising: primitive and barycentrics, then object and 1, or the
// direction and 0. Whole numbers are split, as only those up to 24 bits are exact.
[shader("compute")] [numthreads(8, 8, 1)]
void csHits(uint3 id : SV_DispatchThreadID)
{
#if TEMPORAL
    if (any(id.xy >= gP.size)) return;
    uint at = (id.y * gP.size.x + id.x) * 2, h = hash(id.x, id.y), transparent = 0;
    float3 o, d;
    float tmin, tmax;
    Hit hit;
    bool found = cameraRayAt(id.xy, 0, 0, 0.5, o, d, tmin, tmax);
    if (found) found = traceClosest(o, d, tmin, tmax, RAY_CAMERA, h, transparent, hit);
    gBake[at] = found ? float4(hit.tri & 0xffff, hit.tri >> 16, hit.bary) : float4(d, 0);
    gBake[at + 1] = found ? float4(hit.obj & 0xffff, hit.obj >> 16, 1, 0) : float4(0);
#endif
}

// Adaptive sampling with the convergence test of Cycles (film/adaptive_sampling.h). The w component
// of the second image is not zero for pixels that have converged.
[shader("compute")] [numthreads(8, 4, 1)]
void csConverge(uint3 id : SV_DispatchThreadID)
{
#if ADAPTIVE
    if (any(id.xy >= gP.size)) return;
    if (id.y < gP.rowBegin || id.y >= gP.rowEnd) return;
    uint index = id.y * gP.size.x + id.x, other = index + gP.size.x * gP.size.y;
    if (gAccum[other].w != 0) return;
    float4 all = gAccum[index];
    float scale = gP.exposure / all.w;
    float3 diff = abs(all.xyz - 2 * gAccum[other].xyz);
    float intensity = (all.x + all.y + all.z) * scale;
    float error = (diff.x + diff.y + diff.z) * scale / (0.0001 + (intensity < 1 ? safeSqrt(intensity) : intensity));
    if (error < gP.noiseThreshold) gAccum[other].w = 1;
#endif
}

// A noisy pixel keeps its neighbours going too. Unfinished pixels are listed in blocks of 8 by 4.
[shader("compute")] [numthreads(8, 4, 1)]
void csList(uint3 id : SV_DispatchThreadID)
{
#if ADAPTIVE
    bool need = false;
    uint index = id.y * gP.size.x + id.x, n = gP.size.x * gP.size.y;
    if (all(id.xy < gP.size) && id.y >= gP.rowBegin && id.y < gP.rowEnd) {
        for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) {
            int2 q = int2(id.xy) + int2(x, y);
            if (all(q >= 0) && all(q < int2(gP.size))) need = need || gAccum[n + q.y * gP.size.x + q.x].w == 0;
        }
    }
#if CPU
    if (need) {
        uint first;
        cpuCount(gActive, 0, first);
        gActive[1 + first] = index;
    }
#else
    uint count = WaveActiveCountBits(need), first = 0;
    if (WaveIsFirstLane()) InterlockedAdd(gActive[0], count, first);
    first = WaveReadLaneFirst(first) + WavePrefixCountBits(need);
    if (need) gActive[1 + first] = index;
#endif
#endif
}

// Runs after csList, so that every pixel of csList sees the same state.
[shader("compute")] [numthreads(64, 1, 1)]
void csReopen(uint3 id : SV_DispatchThreadID)
{
#if ADAPTIVE
    uint i = id.x + id.y * 65535 * 64;
    if (i < gActive[0]) gAccum[gP.size.x * gP.size.y + gActive[1 + i]].w = 0;
#endif
}

// Turns the accumulated squared contributions into selection probabilities.
[shader("compute")] [numthreads(64, 1, 1)]
void csCells(uint3 id : SV_DispatchThreadID)
{
#if NUM_GROUPS > 0
    uint cell = id.x;
    if (cell >= NUM_CELLS) return;
    float total = 0, power = 0;
    for (uint g = 0; g < NUM_GROUPS; g++) { total += sqrt(gCellSums.Load<float>((cell * NUM_GROUPS + g) * 4)); power += gGroups[g].power; }
    float floorP = total > 0 ? 0.1 : 1;
    float acc = 0;
    for (uint g = 0; g < NUM_GROUPS; g++) {
        float prior = 0.5 / NUM_GROUPS + 0.5 * gGroups[g].power / power;
        float w = total > 0 ? sqrt(gCellSums.Load<float>((cell * NUM_GROUPS + g) * 4)) / total : 0;
        acc += floorP * prior + (1 - floorP) * w;
        gCells[NUM_CELLS + cell * NUM_GROUPS + g] = asuint(g == NUM_GROUPS - 1 ? 1.0 : min(acc, 1.0));
    }
#endif
}

// Average emission of a triangle, so only triangles that emit become light sources.
[shader("compute")] [numthreads(64, 1, 1)]
void csEmission(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x + id.y * 65535 * 64;
    uint n, st;
    gBake.GetDimensions(n, st);
    if (i >= n) return;
    Tri t = gTris[i];
    uint mat = t.mat & 0xffff;
    float3 sum = 0;
    uint h = hash(i, 77);
    if ((gMaterials[mat].flags & MAT_EMISSIVE) != 0) {
        for (uint s = 0; s < 256; s++) {
            float2 u = float2((s + 0.5) / 256.0, float(reversebits(s)) * 2.3283064365386963e-10);
            float su = sqrt(u.x);
            float3 dir = normalize(cross(t.e1, t.e2));
            Ctx c = surfaceContext(t, i, t.obj, float2(su * (1 - u.y), su * u.y), dir);
            c.ray = RAY_DIFFUSE; c.rayLength = 1;
            float o = evalOpacity(mat, c, h).w;
            Bsdf b = {};
            evalSurface(mat, c, b, h);
            sum += max(b.emission, 0) * o / 256;
        }
    }
    if ((t.mat & (PRIM_SPHERE | PRIM_CURVE)) != 0) sum = 0;  // Glowing spheres and curves are only found by chance.
    float3 cr = cross(t.e1, t.e2);
#if HAS_INSTANCES
    if ((t.mat & PRIM_LOCAL) != 0) cr = cross(toWorldDir(t.obj, t.e1), toWorldDir(t.obj, t.e2));
#endif
    gBake[i] = float4(sum, 0.5 * length(cr));
}

// How far each corner of a triangle moves by the displacement of its material, in object space.
[shader("compute")] [numthreads(64, 1, 1)]
void csDisplace(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x + id.y * 65535 * 64;
    if (i >= gP.numTris) return;
    Tri t = gTris[i];
    uint mat = t.mat & 0xffff;
    for (uint k = 0; k < 3; k++) {
        float4 r = 0;
        if ((gMaterials[mat].flags & MAT_DISPLACES) != 0 && (t.mat & (PRIM_SPHERE | PRIM_CURVE)) == 0) {
            Ctx c = surfaceContext(t, i, t.obj, float2(k == 1 ? 1 : 0, k == 2 ? 1 : 0), -normalize(cross(t.e1, t.e2)));
            uint h = hash(i, k);
            float3 d = evalDisplacement(mat, c, h);
            Object o = gObjects[t.obj];
            r = float4(dot(o.toObject[0].xyz, d), dot(o.toObject[1].xyz, d), dot(o.toObject[2].xyz, d), 1);
        }
        gBake[i * 3 + k] = r;
    }
}

// Brightness of the world for each piece of the map that directions are sampled from.
[shader("compute")] [numthreads(8, 8, 1)]
void csWorld(uint3 id : SV_DispatchThreadID)
{
#ifdef WORLD_W
    if (id.x >= WORLD_W || id.y >= WORLD_H) return;
    float3 sum = 0;
    uint h = hash(id.x, id.y);
    for (uint i = 0; i < 16; i++) {
        float2 u = (float2(id.xy) + (float2(i % 4, i / 4) + 0.5) / 4) / float2(WORLD_W, WORLD_H);
        float phi = TWO_PI * u.x - PI, theta = PI * u.y, s = sin(theta);
        float3 e = evalBackground(float3(s * cos(phi), s * sin(phi), cos(theta)), RAY_DIFFUSE, h);
        sum += all(isfinite(e)) ? max(e, 0) : float3(0);
    }
    gBake[id.y * WORLD_W + id.x] = float4(sum / 16, 1);
#endif
}

#ifndef MAJORANT_SCALE
#define MAJORANT_SCALE 1.1
#endif
// Upper bounds of extinction and emission per majorant cell.
[shader("compute")] [numthreads(4, 4, 4)]
void csMajorant(uint3 id : SV_DispatchThreadID)
{
#if NUM_VOLUMES > 0
    uint vi = gP.firstSample;
    Volume v = gVolumes[vi];
    if (any(id >= uint3(v.cells))) return;
    float3 size = (v.bmax - v.bmin) / float3(v.cells);
    float3 lo = v.bmin + float3(id) * size;
    int3 n = clamp(int3(ceil(size / v.voxel)) + 1, 2, 24);
    float ms = 0, me = 0;
    for (int z = 0; z < n.z; z++) for (int y = 0; y < n.y; y++) for (int x = 0; x < n.x; x++) {
        VolCoef k = volumeAt(vi, lo + size * float3(x, y, z) / float3(n - 1), float3(0, 0, 1), RAY_CAMERA);
        ms = max(ms, maxc(k.s + k.a));
        me = max(me, maxc(k.e));
    }
    gVolCells[v.cellBase + id.x + v.cells.x * (id.y + v.cells.y * id.z)] = asuint(float2(ms * MAJORANT_SCALE, me));
#endif
}

// For CHEAP_VOLUMES: average emission and extinction of the voxels in each coarse cell.
[shader("compute")] [numthreads(4, 4, 4)]
void csVolumeAverage(uint3 id : SV_DispatchThreadID)
{
#if CHEAP_VOLUMES && NUM_VOLUMES > 0
    uint vi = gP.firstSample;
    Volume v = gVolumes[vi];
    if (any(id >= uint3(v.coarse))) return;
    float3 size = (v.bmax - v.bmin) / float3(v.coarse), lo = v.bmin + float3(id) * size;
    const uint n = 5;
    float3 e = 0, st = 0;
    for (uint z = 0; z < n; z++) for (uint y = 0; y < n; y++) for (uint x = 0; x < n; x++) {
        float3 P = lo + size * (float3(x, y, z) + 0.5) / n;
        e += max(volumeAt(vi, P, float3(0, 0, 1), RAY_DIFFUSE).e, 0);
        VolCoef k = volumeAt(vi, P, float3(0, 0, 1), RAY_SHADOW);
        st += max(k.s + k.a, 0);
    }
    e /= n * n * n; st /= n * n * n;
    uint at = v.coarseBase + (id.x + v.coarse.x * (id.y + v.coarse.y * id.z)) * 2;
    gVolCells[at] = packHalf4(float4(e, maxc(st)));
    gVolCells[at + 1] = packHalf4(float4(st, 0));
#endif
}

