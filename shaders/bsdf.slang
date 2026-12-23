// Closure bundle: one instance of every lobe the Principled BSDF needs. The other BSDF nodes map
// onto a subset. The math follows Cycles so both renderers converge to the same image.

static const uint LUT_GGX_E = 0, LUT_GGX_EAVG = 1, LUT_GLASS_E = 2, LUT_GLASS_EAVG = 3, LUT_GLASS_INV_E = 4,
                  LUT_GLASS_INV_EAVG = 5, LUT_SHEEN_A = 6, LUT_SHEEN_B = 7, LUT_SHEEN_E = 8, LUT_IOR_S = 9, LUT_SCHLICK_S = 10, LUT_THIN_FILM = 11, THIN_FILM_SIZE = 512;

struct Bsdf
{
    float3 N, Ng, V;            // Smooth normal, geometric normal, view direction.
    bool bumpCorrection;
    float3 emission;

    float3 wd; float3 Nd;       // Diffuse.
#if HAS_OREN_NAYAR
    float sigma; float3 onColor;
#endif
#if HAS_TRANSLUCENT
    float3 wt;
#endif
    // Reflection: metallic and dielectric share one microfacet distribution.
    float3 Ns; float ax, ay;
    float3 wm, f0m, f90m, bm;
    float3 ws, f0s; float eta;
#if HAS_ANISO
    float3 T;
#endif
#if HAS_GLASS
    float3 wg, gR, gT, f0g; float etaG, ag; uint fresnelG;  // 0 Schlick remap, 1 dielectric, 2 refraction only.
    float3 Ngl;
#if HAS_ANISO
    float agy; float3 Tgl;
#endif
#endif
#if HAS_COAT
    float3 wc, Nc; float ac, etaC;
#endif
#if HAS_SHEEN
    float3 wh, Nh; float ha, hb;
#endif
#if HAS_SSS
    float3 wb, sssRadius, sssAlbedo, Nb; float sssAniso, sssAlpha, sssIor; uint sssMode;
#endif
#if HAS_THIN_FILM
    float filmT, filmN, filmG;  // Thickness, IOR, and the IOR for the glass lobe.
#endif
#if HAS_CONDUCTOR
    bool conductorIor;          // f0m and f90m hold a complex IOR.
#endif
#if HAS_DISPERSION
    bool dispersive;
#endif
#if HAS_HOLDOUT
    bool holdout;
#endif
#if HAS_PORTAL
    float pq; float3 wq, portalP, portalD;
#endif
#if HAS_EXTRA
    uint xt; float px;          // See closures.slang.
    float3 wx, Nx, Tx, Zx, xs, xc; float4 xa, xb;
#endif
    // Selection weights.
    float pd, pr, pt, pg, pc, ph, pb;

    [mutating] void reset(Ctx c)
    {
        N = c.N; Ng = c.Ng; V = c.I; Nd = c.N; Ns = c.N;
        ax = ay = 1; eta = 1;
    }
    // SR_BSDF_HAS_TRANSMISSION in Cycles.
    bool transmits()
    {
        bool t = false;
#if HAS_TRANSLUCENT
        t = t || pt > 0;
#endif
#if HAS_GLASS
        t = t || pg > 0;
#endif
#if HAS_EXTRA
        t = t || (px > 0 && (xt == X_HAIR_T || xt >= X_CHIANG));
#endif
        return t;
    }
    float totalP()
    {
        float s = pd + pr;
#if HAS_TRANSLUCENT
        s += pt;
#endif
#if HAS_GLASS
        s += pg;
#endif
#if HAS_COAT
        s += pc;
#endif
#if HAS_SHEEN
        s += ph;
#endif
#if HAS_SSS
        s += pb;
#endif
#if HAS_EXTRA
        s += px;
#endif
#if HAS_PORTAL
        s += pq;
#endif
        return s;
    }
}

float f0FromIor(float ior) { return sqr((ior - 1) / (ior + 1)); }
float iorFromF0(float f0) { float s = sqrt(clamp(f0, 0, 0.99)); return (1 + s) / (1 - s); }
float dielectricFss(float eta)
{
    return eta < 1 ? 0.997118 + eta * (0.1014 - eta * (0.965241 + eta * 0.130607)) : (eta - 1) / (4.08567 + 1.00071 * eta);
}

float fresnelDielectric(float cosi, float eta, out float cost)
{
    float g = 1 - (1 - cosi * cosi) / (eta * eta);
    if (g <= 0) { cost = 0; return 1; }
    cost = sqrt(g);
    float rs = (cosi - eta * cost) / (cosi + eta * cost);
    float rp = (cost - eta * cosi) / (cost + eta * cosi);
    return 0.5 * (rs * rs + rp * rp);
}

float3 fresnelMetal(Bsdf b, float c)
{
#if HAS_CONDUCTOR
    if (b.conductorIor) {
#if HAS_THIN_FILM
        if (b.filmT > 0.1) return float3(iridescence(0, b.filmT, b.filmN, b.f0m.x, b.f90m.x, -1, c), iridescence(1, b.filmT, b.filmN, b.f0m.y, b.f90m.y, -1, c), iridescence(2, b.filmT, b.filmN, b.f0m.z, b.f90m.z, -1, c));
#endif
        return conductor(b.f0m, b.f90m, c);
    }
#endif
#if HAS_THIN_FILM
    if (b.filmT > 0.1) return filmMetal(b.filmT, b.filmN, b.f0m, b.bm, c);
#endif
    float s = saturate(1 - c), s2 = s * s, s5 = s2 * s2 * s;
    return max(lerp(b.f0m, b.f90m, s5) - b.bm * (c * s5 * s), 0);
}
float3 fresnelSpec(Bsdf b, float c)
{
#if HAS_THIN_FILM
    if (b.filmT > 0.1) return filmSchlick(b.filmT, b.filmN, b.eta, b.f0s, c);
#endif
    float ct;
    float F = fresnelDielectric(c, b.eta, ct), f0 = f0FromIor(b.eta);
    return lerp(b.f0s, float3(1), saturate((F - f0) / (1 - f0)));
}

float3 validReflection(float3 Ng, float3 I, float3 N)
{
    float3 R = 2 * dot(N, I) * N - I;
    float Iz = dot(I, Ng);
    float t = min(0.9 * Iz, 0.01);
    if (dot(Ng, R) >= t) return N;
    float3 X = safeNormalize(N - dot(N, Ng) * Ng, N);
    float Ix = dot(I, X);
    float a = sqr(Ix) + sqr(Iz), b = 2 * (a + Iz * t), c = sqr(t + Iz);
    float d = safeSqrt(b * b - 4 * a * c);
    float Nz2 = 0.25 * (Ix < 0 ? b + d : b - d) / a;
    return safeSqrt(1 - Nz2) * X + safeSqrt(Nz2) * Ng;
}
float3 specularNormal(Bsdf b, float3 N)
{
    return (!b.bumpCorrection || all(b.Ng == N)) ? N : validReflection(b.Ng, b.V, N);
}

float ggxLambda(float a2, float c)
{
    float c2 = c * c;
    return 0.5 * (sqrt(1 + a2 * (1 - c2) / c2) - 1);
}
float ggxD(float a2, float c)
{
    float d = (a2 - 1) * c * c + 1;
    return a2 / (PI * d * d);
}
float anisoLambda(float ax, float ay, float3 v)
{
    return 0.5 * (sqrt(1 + (sqr(ax * v.x) + sqr(ay * v.y)) / sqr(v.z)) - 1);
}
float anisoD(float ax, float ay, float3 h)
{
    float3 k = h / float3(ax, ay, 1);
    return 1 / (PI * ax * ay * sqr(dot(k, k)));
}
float3 sampleVndf(float3 v, float ax, float ay, float2 u)
{
    float3 w = normalize(float3(ax * v.x, ay * v.y, v.z));
    // Spherical caps, Dupuy and Benyoub 2023.
    float phi = TWO_PI * u.x;
    float z = (1 - u.y) * (1 + w.z) - w.z;
    float s = safeSqrt(1 - z * z);
    float3 h = float3(s * cos(phi), s * sin(phi), z) + w;
    return normalize(float3(ax * h.x, ay * h.y, max(h.z, 1e-9)));
}

struct Energy { float scale; float3 darkening; }
Energy preserveEnergy(float E, float Eavg, float3 Fss)
{
    float missing = (1 - E) / E;
    Energy e;
    e.scale = 1 + missing;
    float3 Fms = Fss * Eavg / (1 - Fss * (1 - Eavg));
    e.darkening = (1 + Fms * missing) / e.scale;
    return e;
}
// Dispersion follows the OpenPBR specification. The path keeps one wavelength, see Ctx.
float dispersedIor(inout Bsdf b, Ctx c, float ior, float inverseAbbe)
{
#if HAS_DISPERSION
    if (inverseAbbe > 0) {
        static const float D = 0.5876, C = 0.6563, F = 0.4861;
        float B = (ior - 1) * inverseAbbe / (1 / (F * F) - 1 / (C * C));
        b.dispersive = true;
        return ior - B / (D * D) + B / sqr(c.wavelength);
    }
#endif
    return ior;
}

Energy ggxEnergy(float rough, float mu, float3 Fss, bool multi)
{
    if (!multi) { Energy e; e.scale = 1; e.darkening = 1; return e; }
    return preserveEnergy(lut(LUT_GGX_E, rough, sqrt(mu), 0, float3(32, 32, 1)), lut(LUT_GGX_EAVG, rough, 0, 0, float3(32, 1, 1)), Fss);
}

struct Principled
{
    float3 baseColor; float metallic; float roughness; float ior; float alpha; float3 normal;
    float diffuseRoughness;
    float sssWeight; float3 sssRadius; float sssScale; float sssAniso; float sssIor; uint sssMode;
    float specularLevel; float3 specularTint; float anisotropic; float anisoRotation; float3 tangent;
    float transmission;
    float coatWeight; float coatRoughness; float coatIor; float3 coatTint; float3 coatNormal;
    float sheenWeight; float sheenRoughness; float3 sheenTint;
    float3 emissionColor; float emissionStrength;
    float filmThickness; float filmIor;
    bool thinWall; float dispersion;
    bool multiGgx;
}

// With caustics disabled, surfaces lit by a diffuse bounce lose their glossy lobes.
bool causticsReflective(Ctx c) { return CAUSTICS_REFLECTIVE || c.ray != RAY_DIFFUSE; }
bool causticsRefractive(Ctx c) { return CAUSTICS_REFRACTIVE || c.ray != RAY_DIFFUSE; }

float3 layered(float3 albedo, float3 w) { return clamp(w - albedo, 0, max(w, 0)); }

float3 rotateAround(float3 p, float3 axis, float angle)
{
    float c = cos(angle), s = sin(angle);
    return p * c + cross(axis, p) * s + axis * dot(axis, p) * (1 - c);
}

void setupGlass(inout Bsdf b, float3 weight, float3 N, float ax, float ay, float3 T, float ior, bool back, float3 tintR, float3 tintT, float3 f0,
                uint fresnel, bool multi)
{
#if HAS_GLASS
    b.Ngl = N;
    b.ag = ax;
#if HAS_ANISO
    b.agy = ay; b.Tgl = T;
#endif
    float alpha = sqrt(ax * ay);
    b.etaG = back ? 1 / ior : ior;
#if HAS_THIN_FILM
    b.filmG = back ? b.filmN / ior : b.filmN;
#endif
    b.gR = tintR; b.gT = tintT; b.f0g = f0; b.fresnelG = fresnel;
    b.wg = weight;
    float mu = saturate(dot(b.V, N));
    float rough = sqrt(alpha), z = sqrt(abs((ior - 1) / (ior + 1)));
    float3 est = 1;
    if (fresnel == 0) {
        float ct; float F = fresnelDielectric(mu, b.etaG, ct), F0 = f0FromIor(b.etaG);
        float3 r = lerp(f0, float3(1), saturate((F - F0) / (1 - F0)));
#if HAS_THIN_FILM
        if (b.filmT > 0.1) r = filmSchlick(b.filmT, b.filmG, b.etaG, f0, mu);
#endif
        est = r * tintR + (1 - r) * tintT;
    } else if (fresnel == 1) est = max(tintR, tintT);
    b.pg = avg(abs(weight)) * avg(est);
    if (multi && fresnel != 2) {
        uint t = b.etaG < 1 ? LUT_GLASS_INV_E : LUT_GLASS_E, ta = b.etaG < 1 ? LUT_GLASS_INV_EAVG : LUT_GLASS_EAVG;
        float3 Fss = fresnel == 0 ? tintT : float3(1);
        Energy e = preserveEnergy(lut(t, rough, sqrt(mu), z, float3(32, 32, 32)), lut(ta, rough, z, 0, float3(32, 32, 1)), Fss);
        b.wg *= e.darkening * e.scale;
        b.pg *= avg(e.darkening);
    }
#endif
}

// Returns the bundle for the opaque part of the surface; alpha is handled by the caller.
Bsdf principled(Ctx c, Principled p, uint matFlags)
{
    Bsdf b = {};
    b.reset(c);
    b.bumpCorrection = (matFlags & MAT_BUMP_CORRECTION) != 0;
    float3 N = safeNormalize(p.normal, c.N);
    float3 weight = 1;
    float3 base = max(p.baseColor, 0), base1 = min(base, 1);
    float rough = saturate(p.roughness), alpha = rough * rough;
    float ior = max(p.ior, 1e-5);

#if HAS_SHEEN
    if (p.sheenWeight > 1e-5) {
        float3 cn = safeNormalize(p.coatNormal, c.N);
        b.Nh = safeNormalize(lerp(N, cn, saturate(p.coatWeight)));
        float r = clamp(p.sheenRoughness, 1e-3, 1), mu = dot(b.Nh, c.I);
        b.ha = lut(LUT_SHEEN_A, mu, r, 0, float3(32, 32, 1));
        b.hb = lut(LUT_SHEEN_B, mu, r, 0, float3(32, 32, 1));
        float e = lut(LUT_SHEEN_E, mu, r, 0, float3(32, 32, 1));
        if (abs(b.ha) >= 1e-5 && e >= 1e-5) {
            b.wh = p.sheenWeight * weight * max(p.sheenTint, 0) * e;
            b.ph = avg(b.wh);
            weight = layered(p.sheenWeight * weight * e, weight);
        }
    }
#endif
#if HAS_COAT
    if (p.coatWeight > 1e-5) {
        b.etaC = max(p.coatIor, 1);
        b.Nc = specularNormal(b, safeNormalize(p.coatNormal, c.N));
        b.ac = sqr(saturate(p.coatRoughness));
        float mu = saturate(dot(c.I, b.Nc));
        float3 tint = max(p.coatTint, 0);
        if (any(tint != 1)) tint = pow(tint, b.etaC / sqrt(sqr(b.etaC) - (1 - mu * mu)));
        float r = sqrt(b.ac);
        float F = lerp(f0FromIor(b.etaC), 1, lut(LUT_IOR_S, r, sqrt(mu), sqrt((b.etaC - 1) / (b.etaC + 1)), float3(32, 32, 32)));
        if (causticsReflective(c)) {
            Energy e = ggxEnergy(r, mu, float3(dielectricFss(b.etaC)), true);
            b.wc = p.coatWeight * weight * e.darkening * e.scale;
            b.pc = avg(p.coatWeight * weight) * F * avg(e.darkening);
        } else F = 0;
        weight = layered((1 - tint * (1 - F)) * p.coatWeight * weight, weight);
    }
#endif
    b.emission = p.emissionColor * p.emissionStrength * weight;

    b.Ns = specularNormal(b, N);
    b.ax = b.ay = alpha;
#if HAS_THIN_FILM
    b.filmT = p.filmThickness; b.filmN = max(p.filmIor, 1e-5);
#endif
#if HAS_ANISO
    if (p.anisotropic > 0) {
        float aspect = sqrt(1 - saturate(p.anisotropic) * 0.9);
        b.ax = alpha / aspect; b.ay = alpha * aspect;
        b.T = p.anisoRotation != 0 ? rotateAround(p.tangent, N, p.anisoRotation * TWO_PI) : p.tangent;
    }
#endif
    float lrough = sqrt(sqrt(b.ax * b.ay));
    float mu = saturate(dot(c.I, b.Ns)), muY = sqrt(mu);

    float metallic = saturate(p.metallic);
    float3 tint = max(p.specularTint, 0);
    if (metallic > 1e-5) {
        float3 w = metallic * weight;
        b.f0m = base1; b.f90m = 1;
        float f5 = 0.462664;  // (6/7)^5
        b.bm = all(tint == 1) ? float3(0) : lerp(base1, float3(1), f5) * (7.0 / (f5 * 6.0 / 7.0)) * (1 - min(tint, 1));
        float s = lut(LUT_SCHLICK_S, lrough, muY, 0.5, float3(32, 32, 32));
        Energy e = ggxEnergy(lrough, mu, lerp(base1, float3(1), 1.0 / 21.0) - b.bm / 126.0, p.multiGgx);
        if (causticsReflective(c)) {
            b.wm = w * e.darkening * e.scale;
#if HAS_THIN_FILM
            if (b.filmT > 0.1) b.pr += avg(w) * avg(filmMetal(b.filmT, b.filmN, b.f0m, b.bm, mu)) * avg(e.darkening);
            else
#endif
            b.pr += avg(w) * avg(lerp(base1, float3(1), s)) * avg(e.darkening);
        }
        weight *= 1 - metallic;
    }
#if HAS_GLASS
    float trans = saturate(p.transmission);
    if (trans > 1e-5) {
        float3 T = 0;
#if HAS_ANISO
        T = b.T;
#endif
#if HAS_EXTRA
        if (p.thinWall) {
            float filmT = 0, filmN = 1;
#if HAS_THIN_FILM
            filmT = b.filmT; filmN = b.filmN;
#endif
            float at = thinAlpha(alpha, ior);
            b.xt = X_THIN; b.Nx = b.Ns; b.xa.x = alpha; b.xa.y = at;
            thinGlass(mu, ior, tint, base1, filmT, filmN, causticsReflective(c), causticsRefractive(c), b.wx, b.xs);
            Energy e = ggxEnergy(rough, mu, saturate(tint), true);
            b.wx *= trans * weight * e.darkening * e.scale;
            b.xs *= trans * weight * ggxEnergy(sqrt(at), mu, float3(1), true).scale;
            if (at * at <= SINGULAR && c.ray != RAY_CAMERA) b.xs = 0;       // Handled as transparency.
            b.px = avg(b.wx + b.xs);
        } else
#endif
        setupGlass(b, trans * weight, b.Ns, b.ax, b.ay, T, dispersedIor(b, c, ior, p.dispersion), c.backfacing, float3(causticsReflective(c) ? 1 : 0), causticsRefractive(c) ? sqrt(base1) : float3(0), saturate(f0FromIor(ior) * tint), 0, p.multiGgx);
#if HAS_DISPERSION
        if (b.dispersive) b.wg *= c.spectral;
#endif
        weight *= 1 - trans;
    }
#endif
    float eta = ior, f0 = f0FromIor(ior), level = max(p.specularLevel, 0);
    if (level != 0.5) {
        f0 *= 2 * level;
        eta = iorFromF0(f0);
        if (ior < 1) eta = 1 / eta;
    }
#if HAS_THIN_FILM
    bool film = b.filmT > 0.1;
#else
    bool film = false;
#endif
    if ((eta != 1 || film) && any(weight > 0) && causticsReflective(c)) {
        b.eta = eta;
        b.f0s = saturate(f0 * tint);
        float s = lut(LUT_IOR_S, lrough, muY, sqrt(abs((eta - 1) / (eta + 1))), float3(32, 32, 32));
        float3 est = lerp(b.f0s, float3(1), s);
#if HAS_THIN_FILM
        if (film) est = filmSchlick(b.filmT, b.filmN, eta, b.f0s, mu);
#endif
        float F0 = f0FromIor(eta);
        Energy e = ggxEnergy(lrough, mu, lerp(b.f0s, float3(1), saturate((dielectricFss(eta) - F0) / (1 - F0))), p.multiGgx);
        float3 w = weight * e.darkening;
        b.ws = w * e.scale;
        b.pr += avg(w) * avg(est);
        weight = layered(w * maxc(est), weight);
    }
    float sssW = 0;
#if HAS_EXTRA && HAS_TRANSLUCENT
    if (p.thinWall && p.sssWeight > 1e-5) {
        sssW = saturate(p.sssWeight);
        b.wd = base1 * sssW * weight * saturate(0.5 * (1 - p.sssAniso));
        b.wt = base1 * sssW * weight * saturate(0.5 * (1 + p.sssAniso));
        b.pt = avg(b.wt);
        b.Nd = N;
        p.sssWeight = 0;
    }
#endif
#if HAS_SSS
    if (!p.thinWall) {
    sssW = saturate(p.sssWeight);
    if (sssW > 1e-5) {
        b.wb = base1 * sssW * weight;
        b.sssRadius = max(p.sssRadius * p.sssScale, 0);
        b.sssAlbedo = base1;
        b.Nb = b.Ns; b.sssAlpha = alpha; b.sssMode = p.sssMode;
        b.sssIor = clamp(p.sssMode == 5 ? p.sssIor : eta, 1.01, 3.8);
        b.sssAniso = clamp(p.sssAniso, -0.99, p.sssMode == 6 ? 0.99 : 0.9);
        if (p.sssMode == 5) b.sssAlpha = 1;
        if (minc(b.sssRadius) < 1e-8) {
            float3 k = select(b.sssRadius < 1e-8, float3(1), float3(0));
            b.wd += b.wb * k; b.wb *= 1 - k; b.sssRadius *= 1 - k;
        }
        if (p.sssMode == 3 && c.diffuseDepth > 0) { b.wd += b.wb; b.wb = 0; }
        if (p.sssMode <= 4) b.sssRadius *= 0.25 * INV_PI;
        if (p.sssMode == 3) b.sssRadius /= 1.9 - base1 + 3.5 * sqr(base1 - 0.8);
        b.pb = avg(b.wb);
    } else sssW = 0;
    }
#endif
    b.Nd = N;
    b.wd += base * (1 - sssW) * weight;
    b.pd = avg(b.wd);
#if HAS_OREN_NAYAR
    b.sigma = saturate(p.diffuseRoughness); b.onColor = base1;
#endif
    return b;
}

// Bump shadowing: rejects light leaking through geometry due to normal maps. See Cycles bsdf.h.
float bumpShadow(Bsdf b, float3 N, float3 L, bool diffuse, bool isEval)
{
    if (all(N == b.N)) return 1;
    float nsl = dot(b.N, L), nsn = dot(b.N, N);
    if (nsl * nsn * dot(N, L) < 0 && (isEval || diffuse)) return 0;
    if (!diffuse || !b.bumpCorrection) return 1;
    float ci = abs(nsl), cd = abs(nsn);
    if (cd >= 1 || ci >= 1) return 1;
    if (ci < 1e-6) return 0;
    return 1 / (1 + ggxLambda(saturate(0.125 * (1 / (cd * cd) - 1)), ci));
}

#if HAS_OREN_NAYAR
float orenG(float c)
{
    if (c < 1e-6) return (PI / 2 - 2.0 / 3.0) - c;
    float s = safeSqrt(1 - c * c), t = acos(min(c, 1));
    return s * (t - 2.0 / 3.0 - s * c) + 2.0 / 3.0 * (s / c) * (1 - s * s * s);
}
float3 orenNayar(Bsdf b, float3 n, float3 L)
{
    float nl = max(dot(n, L), 0), nv = max(dot(n, b.V), 0);
    float A = 1 / (PI + b.sigma * (PI / 2 - 2.0 / 3.0)), B = b.sigma * A;
    float Eavg = A * PI + ((TWO_PI - 5.6) / 3) * B;
    float3 al = saturate(b.onColor);
    float3 Ems = INV_PI * al * (Eavg / (1 - Eavg)) / (1 - al * (1 - Eavg));
    float t = dot(L, b.V) - nl * nv;
    if (t > 0) t /= max(nl, nv) + 1e-30;
    return nl * (A + B * t + Ems * (1 - (A * PI + B * orenG(nv))) * (1 - (A * PI + B * orenG(nl))));
}
#endif

static const float SINGULAR = 2e-10;

struct Eval { float3 diffuse; float3 glossy; float pdf; }

// Value (times cosine) of all lobes for light direction L, and the sampling density.
Eval evalBsdf(Bsdf b, float3 L, bool isEval)
{
    Eval r = {};
    float inv = b.totalP();
    inv = inv > 0 ? 1 / inv : 0;
    float nl = dot(b.Nd, L);
    if (nl > 0 && b.pd > 0) {
        float3 f = nl * INV_PI;
#if HAS_OREN_NAYAR
        if (b.sigma > 1e-5) f = orenNayar(b, b.Nd, L);
#endif
        r.diffuse += b.wd * f * bumpShadow(b, b.Nd, L, true, isEval);
        r.pdf += b.pd * nl * INV_PI;
    }
#if HAS_TRANSLUCENT
    if (nl < 0 && b.pt > 0) {
        r.diffuse += b.wt * (-nl * INV_PI) * bumpShadow(b, b.Nd, L, true, isEval);
        r.pdf += b.pt * -nl * INV_PI;
    }
#endif
    if (b.pr > 0 && b.ax * b.ay > SINGULAR) {
        float ni = dot(b.Ns, b.V), no = dot(b.Ns, L);
        if (ni > 0 && no > 0) {
            float3 H = normalize(b.V + L);
            float hi = dot(H, b.V), nh = dot(b.Ns, H), D, li, lo;
#if HAS_ANISO
            if (b.ax != b.ay) {
                float3 X = safeNormalize(b.T - b.Ns * dot(b.Ns, b.T), b.T), Y = cross(b.Ns, X);
                D = anisoD(b.ax, b.ay, float3(dot(X, H), dot(Y, H), nh));
                li = anisoLambda(b.ax, b.ay, float3(dot(X, b.V), dot(Y, b.V), ni));
                lo = anisoLambda(b.ax, b.ay, float3(dot(X, L), dot(Y, L), no));
            } else
#endif
            {
                float a2 = b.ax * b.ay;
                D = ggxD(a2, nh); li = ggxLambda(a2, ni); lo = ggxLambda(a2, no);
            }
            float k = D * 0.25 / ni;
            r.pdf += b.pr * k / (1 + li);
            if (bumpShadow(b, b.Ns, L, false, isEval) > 0)
                r.glossy += (b.wm * fresnelMetal(b, hi) + b.ws * fresnelSpec(b, hi)) * (k / (1 + li + lo));
        }
    }
#if HAS_COAT
    if (b.pc > 0 && b.ac * b.ac > SINGULAR) {
        float ni = dot(b.Nc, b.V), no = dot(b.Nc, L);
        if (ni > 0 && no > 0) {
            float3 H = normalize(b.V + L);
            float a2 = b.ac * b.ac, li = ggxLambda(a2, ni), k = ggxD(a2, dot(b.Nc, H)) * 0.25 / ni, ct;
            r.pdf += b.pc * k / (1 + li);
            if (bumpShadow(b, b.Nc, L, false, isEval) > 0)
                r.glossy += b.wc * (fresnelDielectric(dot(H, b.V), b.etaC, ct) * k / (1 + li + ggxLambda(a2, no)));
        }
    }
#endif
#if HAS_SHEEN
    if (b.ph > 0) {
        float3 X = safeNormalize(b.V - b.Nh * dot(b.Nh, b.V), float3(0)), Y;
        if (all(X == 0)) basis(b.Nh, X, Y);
        Y = cross(b.Nh, X);
        float3 o = float3(dot(X, L), dot(Y, L), dot(b.Nh, L));
        float len = sqr(b.ha * o.x + b.hb * o.z) + sqr(b.ha * o.y) + sqr(o.z);
        float v = INV_PI * max(o.z, 0) * sqr(b.ha / len);
        r.diffuse += b.wh * v * bumpShadow(b, b.Nh, L, true, isEval);
        r.pdf += b.ph * v;
    }
#endif
#if HAS_EXTRA
    if (b.px > 0) {
        float p;
        float3 f = extraEval(b, L, p);
        if (b.xt == X_TOON || b.xt == X_VELVET) r.diffuse += f * bumpShadow(b, b.Nx, L, true, isEval);
        else r.glossy += f * (b.xt == X_TOON_GLOSSY || b.xt == X_THIN ? bumpShadow(b, b.Nx, L, false, isEval) : 1);
        r.pdf += b.px * p;
    }
#endif
#if HAS_GLASS
#if HAS_ANISO
    if (b.pg > 0 && b.ag * b.agy > SINGULAR) {
#else
    if (b.pg > 0 && b.ag * b.ag > SINGULAR) {
#endif
        float ni = dot(b.Ngl, b.V), no = dot(b.Ngl, L);
        bool tr = no < 0;
        if (ni > 0 && no != 0 && (tr || b.fresnelG != 2) && !(tr && abs(b.etaG - 1) < 1e-4)) {
            float3 H = tr ? -(b.etaG * L + b.V) : b.V + L;
            float il = 1 / max(length(H), 1e-20);
            H *= il;
            float hi = abs(dot(H, b.V));    // H points the other way when light leaves the denser side.
            float3 R, T;
            glassFresnel(b, hi, R, T);
            float a2 = b.ag * b.ag, li, lo, D;
#if HAS_ANISO
            if (b.ag != b.agy) {
                float3 X = safeNormalize(b.Tgl - b.Ngl * dot(b.Ngl, b.Tgl), b.Tgl), Y = cross(b.Ngl, X);
                D = anisoD(b.ag, b.agy, float3(dot(X, H), dot(Y, H), dot(b.Ngl, H)));
                li = anisoLambda(b.ag, b.agy, float3(dot(X, b.V), dot(Y, b.V), ni));
                lo = anisoLambda(b.ag, b.agy, float3(dot(X, L), dot(Y, L), no));
            } else
#endif
            { li = ggxLambda(a2, ni); lo = ggxLambda(a2, no); D = ggxD(a2, dot(b.Ngl, H)); }
            float k = D / ni * (tr ? sqr(b.etaG * il) * abs(hi * dot(H, L)) : 0.25);
            float sum = avg(R + T), pr = sum > 0 ? avg(R) / sum : 0;
            if (sum > 0) {
                r.pdf += b.pg * k * (tr ? 1 - pr : pr) / (1 + li);
                if (bumpShadow(b, b.Ngl, L, false, isEval) > 0) r.glossy += b.wg * (tr ? T : R) * (k / (1 + li + lo));
            }
        }
    }
#endif
    r.pdf *= inv;
    return r;
}

#if HAS_GLASS
void glassFresnel(Bsdf b, float hi, out float3 R, out float3 T)
{
    float ct, F = fresnelDielectric(hi, b.etaG, ct);
    if (b.fresnelG == 2) { R = 0; T = F >= 1 ? float3(0) : b.gT; return; }
    float3 r = F;
    if (b.fresnelG == 0) { float F0 = f0FromIor(b.etaG); r = lerp(b.f0g, float3(1), saturate((F - F0) / (1 - F0))); }
    if (F >= 1) r = 1;
#if HAS_THIN_FILM
    else if (b.filmT > 0.1) r = b.fresnelG == 0 ? filmSchlick(b.filmT, b.filmG, b.etaG, b.f0g, hi) : filmDielectric(b.filmT, b.filmG, b.etaG, hi);
#endif
    R = r * b.gR;
    T = (1 - r) * b.gT;
}
#endif

static const uint LOBE_DIFFUSE = 1, LOBE_GLOSSY = 2, LOBE_TRANSMIT = 4, LOBE_SINGULAR = 8, LOBE_SSS = 16, LOBE_PORTAL = 32, LOBE_GLASS = 64;

struct Sampled
{
    float3 L;
    float3 weight;      // f * cos / pdf.
    float pdf;
    uint lobe;          // 0: failed.
}

// Picks a lobe by its estimated albedo and samples a direction from it.
Sampled sampleBsdf(Bsdf b, float pick, float2 u)
{
    Sampled s = {};
    float total = b.totalP();
    if (!(total > 0)) return s;
    float r = pick * total;
    bool isEval = false;
#if HAS_PORTAL
    if (r < b.pq) { s.lobe = LOBE_PORTAL; s.L = b.portalD; s.weight = b.wq * (total / b.pq); return s; }
    r -= b.pq;
#endif
    if (r < b.pr) {
        float ni = dot(b.Ns, b.V);
        if (ni <= 0) return s;
        s.lobe = LOBE_GLOSSY;
        if (b.ax * b.ay <= SINGULAR) {
            s.L = 2 * ni * b.Ns - b.V;
            if (dot(b.Ng, s.L) <= 0) { s.lobe = 0; return s; }
            s.lobe |= LOBE_SINGULAR;
            s.weight = (b.wm * fresnelMetal(b, ni) + b.ws * fresnelSpec(b, ni)) * (total / b.pr);
            s.pdf = 1e6 * b.pr / total;
            return s;
        }
        float3 X, Y;
#if HAS_ANISO
        if (b.ax != b.ay) { X = safeNormalize(b.T - b.Ns * dot(b.Ns, b.T), b.T); Y = cross(b.Ns, X); } else
#endif
        basis(b.Ns, X, Y);
        float3 h = sampleVndf(float3(dot(X, b.V), dot(Y, b.V), ni), b.ax, b.ay, u);
        float3 H = X * h.x + Y * h.y + b.Ns * h.z;
        s.L = 2 * dot(H, b.V) * H - b.V;
        if (dot(b.Ng, s.L) <= 0 || dot(b.Ns, s.L) <= 0) { s.lobe = 0; return s; }
    }
    else if ((r -= b.pr) < b.pd) {
        s.lobe = LOBE_DIFFUSE;
        s.L = sampleCosine(b.Nd, u);
        if (dot(b.Ng, s.L) <= 0) { s.lobe = 0; return s; }
    }
#if HAS_SSS
    else if ((r -= b.pd) < b.pb) {
        s.lobe = LOBE_SSS;
        s.weight = b.wb * (total / b.pb);
        return s;
    }
#define AFTER_SSS b.pb
#else
#define AFTER_SSS b.pd
#endif
#if HAS_TRANSLUCENT
    else if ((r -= AFTER_SSS) < b.pt) {
        s.lobe = LOBE_DIFFUSE | LOBE_TRANSMIT;
        s.L = sampleCosine(-b.Nd, u);
        if (dot(b.Ng, s.L) >= 0) { s.lobe = 0; return s; }
    }
#define AFTER_TR b.pt
#else
#define AFTER_TR AFTER_SSS
#endif
#if HAS_COAT
    else if ((r -= AFTER_TR) < b.pc) {
        float ni = dot(b.Nc, b.V), ct;
        if (ni <= 0) return s;
        s.lobe = LOBE_GLOSSY;
        if (b.ac * b.ac <= SINGULAR) {
            s.L = 2 * ni * b.Nc - b.V;
            if (dot(b.Ng, s.L) <= 0) { s.lobe = 0; return s; }
            s.lobe |= LOBE_SINGULAR;
            s.weight = b.wc * (fresnelDielectric(ni, b.etaC, ct) * total / b.pc);
            s.pdf = 1e6 * b.pc / total;
            return s;
        }
        float3 X, Y;
        basis(b.Nc, X, Y);
        float3 h = sampleVndf(float3(dot(X, b.V), dot(Y, b.V), ni), b.ac, b.ac, u);
        float3 H = X * h.x + Y * h.y + b.Nc * h.z;
        s.L = 2 * dot(H, b.V) * H - b.V;
        if (dot(b.Ng, s.L) <= 0 || dot(b.Nc, s.L) <= 0) { s.lobe = 0; return s; }
    }
#define AFTER_COAT b.pc
#else
#define AFTER_COAT AFTER_TR
#endif
#if HAS_SHEEN
    else if ((r -= AFTER_COAT) < b.ph) {
        s.lobe = LOBE_DIFFUSE;
        float3 X = safeNormalize(b.V - b.Nh * dot(b.Nh, b.V), float3(0)), Y;
        if (all(X == 0)) basis(b.Nh, X, Y);
        Y = cross(b.Nh, X);
        float2 d = sampleDisk(u);
        float z = safeSqrt(1 - dot(d, d));
        float3 o = normalize(float3(d.x - z * b.hb, d.y, z * b.ha));
        s.L = X * o.x + Y * o.y + b.Nh * o.z;
        if (dot(b.Ng, s.L) <= 0) { s.lobe = 0; return s; }
    }
#define AFTER_SHEEN b.ph
#else
#define AFTER_SHEEN AFTER_COAT
#endif
#if HAS_GLASS
    else if ((r -= AFTER_SHEEN) < b.pg) {
        float ni = dot(b.Ngl, b.V), ct;
        if (ni <= 0) return s;
        float ay = b.ag;
        float3 X, Y;
#if HAS_ANISO
        ay = b.agy;
        if (b.ag != ay) { X = safeNormalize(b.Tgl - b.Ngl * dot(b.Ngl, b.Tgl), b.Tgl); Y = cross(b.Ngl, X); } else
#endif
        basis(b.Ngl, X, Y);
        bool sing = b.ag * ay <= SINGULAR;
        float3 H = b.Ngl;
        if (!sing) {
            float3 h = sampleVndf(float3(dot(X, b.V), dot(Y, b.V), ni), b.ag, ay, u);
            H = X * h.x + Y * h.y + b.Ngl * h.z;
        }
        float hi = dot(H, b.V);
        float3 R, T;
        glassFresnel(b, hi, R, T);
        float sum = avg(R + T);
        if (sum <= 0) return s;
        float pr = avg(R) / sum;
        bool tr = r / b.pg >= pr;
        fresnelDielectric(hi, b.etaG, ct);
        s.L = tr ? normalize(H * (hi / b.etaG - ct) - b.V / b.etaG) : 2 * hi * H - b.V;
        if ((dot(b.Ng, s.L) < 0) != tr || (dot(b.Ngl, s.L) < 0) != tr) return s;
        s.lobe = LOBE_GLOSSY | LOBE_GLASS | (tr ? LOBE_TRANSMIT : 0);
        if (sing || (tr && abs(b.etaG - 1) < 1e-4)) {
            s.lobe |= LOBE_SINGULAR;
            float p = tr ? 1 - pr : pr;
            s.weight = b.wg * (tr ? T : R) * (total / (b.pg * p));
            s.pdf = 1e6 * b.pg * p / total;
            return s;
        }
    }
#define AFTER_GLASS b.pg
#else
#define AFTER_GLASS AFTER_SHEEN
#endif
#if HAS_EXTRA
    else if ((r -= AFTER_GLASS) < b.px) {
        s = extraSample(b, r / b.px, u);
        if (s.lobe == 0) return s;
        if ((s.lobe & LOBE_SINGULAR) != 0 || b.xt == X_HUANG) {
            s.weight *= total / b.px;
            s.pdf *= b.px / total;
            return s;
        }
    }
#endif
    else return s;

    Eval e = evalBsdf(b, s.L, isEval);
    if (!(e.pdf > 0)) { s.lobe = 0; return s; }
    s.pdf = e.pdf;
    s.weight = (e.diffuse + e.glossy) / e.pdf;
    return s;
}

// Widens glossy lobes after a blurry bounce (Filter Glossy).
void blurBsdf(inout Bsdf b, float r)
{
    b.ax = max(b.ax, r); b.ay = max(b.ay, r);
#if HAS_COAT
    b.ac = max(b.ac, r);
#endif
#if HAS_GLASS
    b.ag = max(b.ag, r);
#if HAS_ANISO
    b.agy = max(b.agy, r);
#endif
#endif
#if HAS_EXTRA
    if (b.xt == X_HAIR_R || b.xt == X_HAIR_T) b.xa.xy = max(b.xa.xy, r);
    else if (b.xt == X_CHIANG) b.xa.xyz = max(b.xa.xyz, r);
    else if (b.xt == X_HUANG) b.xa.x = max(b.xa.x, r);
#endif
}

// Simple BSDF nodes.
Bsdf diffuseBsdf(Ctx c, uint flags, float3 color, float roughness, float3 N)
{
    Bsdf b = {}; b.reset(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
    b.Nd = safeNormalize(N, c.N); b.wd = color; b.pd = avg(abs(color));
#if HAS_OREN_NAYAR
    b.sigma = saturate(roughness); b.onColor = color;
#endif
    return b;
}
Bsdf translucentBsdf(Ctx c, uint flags, float3 color, float3 N)
{
    Bsdf b = {}; b.reset(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
#if HAS_TRANSLUCENT
    b.Nd = safeNormalize(N, c.N); b.wt = color; b.pt = avg(abs(color));
#endif
    return b;
}
Bsdf glossyBsdf(Ctx c, uint flags, float3 color, float roughness, float aniso, float rotation, float3 N, float3 T, bool multi)
{
    Bsdf b = {}; b.reset(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
    N = safeNormalize(N, c.N);
    b.Ns = specularNormal(b, N);
    float a = sqr(saturate(roughness));
    b.ax = b.ay = a;
#if HAS_ANISO
    float an = clamp(aniso, -0.99, 0.99);
    if (abs(an) > 1e-4) {
        b.ax = an < 0 ? a / (1 + an) : a * (1 - an);
        b.ay = an < 0 ? a * (1 + an) : a / (1 - an);
        b.T = rotation != 0 ? rotateAround(T, N, rotation * TWO_PI) : T;
    }
#endif
    color = max(color, 0);
    Energy e = ggxEnergy(sqrt(sqrt(b.ax * b.ay)), saturate(dot(c.I, b.Ns)), color, multi);
    b.wm = color * e.darkening * e.scale; b.f0m = 1; b.f90m = 1; b.bm = 0;
    b.pr = avg(color * e.darkening);
    if (!causticsReflective(c)) { b.wm = 0; b.pr = 0; }
    return b;
}
Bsdf glassBsdf(Ctx c, uint flags, float3 color, float roughness, float ior, float3 N, bool refractOnly, bool multi, float aniso = 0, float rotation = 0, float3 T = 0, float filmT = 0, float filmN = 1)
{
    Bsdf b = {}; b.reset(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
    N = specularNormal(b, safeNormalize(N, c.N));
    color = max(color, 0);
    ior = max(ior, 1e-5);
#if HAS_THIN_FILM
    b.filmT = filmT; b.filmN = max(filmN, 1e-5);
#endif
    float a = sqr(saturate(roughness)), ax = a, ay = a;
#if HAS_ANISO
    aniso = clamp(aniso, -0.99, 0.99);
    if (abs(aniso) > 1e-4) {
        ax = aniso < 0 ? a / (1 + aniso) : a * (1 - aniso);
        ay = aniso < 0 ? a * (1 + aniso) : a / (1 - aniso);
        if (rotation != 0) T = rotateAround(T, N, rotation * TWO_PI);
    }
#endif
    setupGlass(b, float3(1), N, ax, ay, T, ior, c.backfacing, causticsReflective(c) ? color : float3(0), causticsRefractive(c) ? color : float3(0), float3(0), refractOnly ? 2 : 1, multi && !refractOnly);
    return b;
}
#if HAS_CONDUCTOR
Bsdf conductorBsdf(Ctx c, uint flags, float3 n, float3 k, float roughness, float aniso, float rotation, float3 N, float3 T, bool multi, float filmT, float filmN)
{
    Bsdf b = {}; b.reset(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
    if (!causticsReflective(c)) return b;
    N = safeNormalize(N, c.N);
    b.Ns = specularNormal(b, N);
    b.conductorIor = true;
    b.f0m = max(n, 0); b.f90m = max(k, 0);
#if HAS_THIN_FILM
    b.filmT = filmT; b.filmN = max(filmN, 1e-5);
#endif
    b.ax = b.ay = sqr(saturate(roughness));
#if HAS_ANISO
    if (aniso > 0) {
        float aspect = sqrt(1 - saturate(aniso) * 0.9);
        b.ax /= aspect; b.ay *= aspect;
        b.T = rotation != 0 ? rotateAround(T, N, rotation * TWO_PI) : T;
    }
#endif
    // Color of repeated reflections from an F82 fit of the reflectance.
    float3 F0 = conductor(b.f0m, b.f90m, 1), F82 = conductor(b.f0m, b.f90m, 1.0 / 7.0);
    float f5 = 0.462664, mu = saturate(dot(c.I, b.Ns));
    float3 B = (lerp(F0, float3(1), f5) - F82) * (7 / (f5 * 6.0 / 7.0));
    Energy e = ggxEnergy(sqrt(sqrt(b.ax * b.ay)), mu, saturate(lerp(F0, float3(1), 1.0 / 21.0) - B / 126.0), multi);
    b.wm = e.darkening * e.scale;
    b.pr = avg(fresnelMetal(b, mu)) * avg(e.darkening);
    return b;
}
#endif
#if HAS_SHEEN
Bsdf sheenBsdf(Ctx c, uint flags, float3 color, float roughness, float3 N)
{
    Bsdf b = {}; b.reset(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
    b.Nh = safeNormalize(N, c.N);
    float r = clamp(roughness, 1e-3, 1), mu = dot(b.Nh, c.I);
    b.ha = lut(LUT_SHEEN_A, mu, r, 0, float3(32, 32, 1));
    b.hb = lut(LUT_SHEEN_B, mu, r, 0, float3(32, 32, 1));
    float e = lut(LUT_SHEEN_E, mu, r, 0, float3(32, 32, 1));
    if (abs(b.ha) >= 1e-5 && e >= 1e-5) { b.wh = color * e; b.ph = avg(abs(b.wh)); }
    return b;
}
#endif
Bsdf emissionBsdf(Ctx c, float3 color, float strength)
{
    Bsdf b = {}; b.reset(c);
    b.emission = color * strength;
    return b;
}
Bsdf nullBsdf(Ctx c) { Bsdf b = {}; b.reset(c); return b; }
