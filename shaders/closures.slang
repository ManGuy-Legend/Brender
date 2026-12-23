// Lobes outside the closure bundle of the Principled BSDF: toon, hair, velvet and thin glass. A material can
// have one of them at a time. The math follows Cycles (Apache-2.0).

static const uint X_TOON = 1, X_TOON_GLOSSY = 2, X_HAIR_R = 3, X_HAIR_T = 4, X_VELVET = 5, X_CHIANG = 6, X_HUANG = 7, X_THIN = 8;

#if HAS_THIN_FILM
// Iridescence after Belcour and Barla 2017.
float2 dielectricPolarized(float ci, float eta, out float ct, out float2 phase)
{
    float k = eta * eta - (1 - ci * ci);
    if (k <= 0) { ct = 0; phase = 1; return 1; }
    ci = abs(ci);
    ct = -safeSqrt(k) / eta;
    float2 r = float2((ci + eta * ct) / (ci - eta * ct), (ct + eta * ci) / (eta * ci - ct));
    phase = float2(r.x >= 0 ? 1 : -1, r.y >= 0 ? 1 : -1);
    return r * r;
}
float2 filmSensitivity(uint ch, float opd) { float x = TWO_PI * opd / 60000; return float2(lut(LUT_THIN_FILM, x, float(ch) / 5, 0, float3(THIN_FILM_SIZE, 6, 1)), lut(LUT_THIN_FILM, x, float(ch + 3) / 5, 0, float3(THIN_FILM_SIZE, 6, 1))); }
float airy(uint ch, float R12, float R23, float opd, float2 phasor)
{
    float T = 1 - R12, R = R12 * R23, r = sqrt(R), Rs = T * T * R23 / (1 - R), sum = Rs + R12, C = Rs - T;
    float2 a = phasor;
    for (uint m = 1; m < 4; m++) {
        C *= r;
        float2 S = filmSensitivity(ch, m * opd);
        sum += C * 2 * dot(a, S);
        a = float2(a.x * phasor.x - a.y * phasor.y, a.x * phasor.y + a.y * phasor.x);
    }
    return sum;
}
// k < 0: dielectric substrate. f82 >= 0: reflectance from the F82 model.
float iridescence(uint ch, float thick, float film, float n, float k, float f82, float ci)
{
    if (thick < 1) film = lerp(1, film, smoothstep(0, 1, thick));
    float c2, c3; float2 p12, p23, R23, ps, pp;
    float2 R12 = dielectricPolarized(ci, film, c2, p12);
    if (all(R12 == 1)) return 1;
    if (k < 0) {
        R23 = dielectricPolarized(-c2, n / film, c3, p23);
        if (all(R23 == 1)) return 1;
        ps = float2(p23.x, 0); pp = float2(p23.y, 0);
    } else {
        float c = -c2, e1 = film, e2 = n, e1s = e1 * e1, e2s = e2 * e2, ks = k * k, two = 2 * e2 * k;
        float t1 = e2s - ks - e1s * (1 - c * c), t2 = sqrt(t1 * t1 + two * two);
        float us = max(0.5 * (t2 + t1), 0), vs = max(0.5 * (t2 - t1), 0), u = sqrt(us), v = sqrt(vs);
        if (f82 >= 0) {
            float q = e2 / e1, kq = sqr(k / e1), F0 = (sqr(q - 1) + kq) / (sqr(q + 1) + kq), f5 = 0.462664, B = (lerp(F0, 1, f5) - f82) * (7 / (f5 * 6 / 7)), s = saturate(1 - c), s5 = s * s * s * s * s;
            R23 = saturate(lerp(F0, 1, s5) - B * c * s5 * s);
        } else {
            float t3 = (e2s - ks) * c, t4 = two * c;
            R23 = float2(safeDiv(sqr(e1 * c - u) + vs, sqr(e1 * c + u) + vs), safeDiv(sqr(t3 - e1 * u) + sqr(t4 - e1 * v), sqr(t3 + e1 * u) + sqr(t4 + e1 * v)));
        }
        ps = float2(-us - vs + sqr(e1 * c), -2 * e1 * c * v);
        pp = float2(sqr((e2s + ks) * c) - e1s * (us + vs), 2 * e1 * c * (two * u - (e2s - ks) * v));
        ps = all(ps == 0) ? float2(1, 0) : normalize(ps); pp = all(pp == 0) ? float2(1, 0) : normalize(pp);
    }
    float opd = -2 * film * thick * c2;
    return saturate(0.5 * (airy(ch, R12.x, R23.x, opd, -ps * p12.x) + airy(ch, R12.y, R23.y, opd, -pp * p12.y)));
}
float3 filmDielectric(float thick, float film, float eta, float c)
{
    return float3(iridescence(0, thick, film, eta, -1, -1, c), iridescence(1, thick, film, eta, -1, -1, c), iridescence(2, thick, film, eta, -1, -1, c));
}
// Rescales the reflectance at normal incidence to f0.
float3 filmSchlick(float thick, float film, float eta, float3 f0, float c)
{
    float3 F = filmDielectric(thick, film, eta, c);
    float r = f0FromIor(eta);
    if (r > 1e-5 && any(F != 1)) F *= lerp(1, f0 / r, saturate((1 - F) / (1 - r)));
    return F;
}
float3 filmMetal(float thick, float film, float3 f0, float3 b, float c)
{
    float3 F;
    for (uint i = 0; i < 3; i++) {
        float f5 = 0.462664, r = min(f0[i], 0.999), g = saturate(lerp(f0[i], 1, f5) - b[i] * f5 * (6.0 / 7.0) / 7), q = sqrt(r);
        float n = lerp((1 + q) / (1 - q), (1 - r) / (1 + r), g), k = safeSqrt((r * sqr(n + 1) - sqr(n - 1)) / (1 - r));
        F[i] = iridescence(i, thick, film, n, k, g, c);
    }
    return F;
}
#endif

float conductorFresnel(float c, float n, float k)
{
    float ns = n * n, ks = k * k, two = 2 * n * k, t1 = ns - ks - (1 - c * c), t2 = sqrt(t1 * t1 + two * two);
    float us = max(0.5 * (t2 + t1), 0), vs = max(0.5 * (t2 - t1), 0), u = sqrt(us), v = sqrt(vs), t3 = (ns - ks) * c, t4 = two * c;
    return 0.5 * (safeDiv(sqr(c - u) + vs, sqr(c + u) + vs) + safeDiv(sqr(t3 - u) + sqr(t4 - v), sqr(t3 + u) + sqr(t4 + v)));
}
float3 conductor(float3 n, float3 k, float c) { return float3(conductorFresnel(c, n.x, k.x), conductorFresnel(c, n.y, k.y), conductorFresnel(c, n.z, k.z)); }

#if HAS_EXTRA
float3 localTo(float3 v, float3 X, float3 Y, float3 Z) { return float3(dot(v, X), dot(v, Y), dot(v, Z)); }
float cosFromSin(float s) { return safeSqrt(1 - s * s); }

// Chiang hair --------------------------------------------------------------------------------
// xs: absorption, xa: variance, scale, primary variance, tilt. xb: ior, offset h.
float bessel0(float x)
{
    x *= x;
    float v = 1 + 0.25 * x, p = x * x, f = 1, k = 16;
    for (int i = 2; i < 10; i++) { f *= float(i * i); v += p / (k * f); p *= x; k *= 4; }
    return v;
}
float longitudinal(float si, float ci, float so, float co, float v)
{
    float iv = 1 / v, ca = ci * co * iv, sa = si * so * iv;
    if (v <= 0.1) {
        float i0 = ca > 12 ? ca + 0.5 * (1 / (8 * ca) - 1.8378770664 - log(ca)) : log(bessel0(ca));
        return exp(i0 - sa - iv + 0.6931 + log(0.5 * iv));
    }
    return exp(-sa) * bessel0(ca) / (sinh(iv) * 2 * v);
}
float logisticCdf(float x, float s) { float a = -x / s; return a > 88 ? 0 : 1 / (1 + exp(a)); }
float azimuthal(float phi, uint p, float s, float go, float gt)
{
    float a = phi - (2 * float(p) * gt - 2 * go + float(p) * PI);
    a = a + PI - TWO_PI * floor((a + PI) / TWO_PI) - PI;
    float v = exp(-abs(a) / s);
    return safeDiv(v / (s * sqr(1 + v)), 1 - 2 * logisticCdf(-PI, s));
}
struct Chiang
{
    float3 A[4]; float E[4]; float ang[6];
    float go, gt, so, co, phiO;
    static Chiang create(Bsdf b)
    {
        Chiang r;
        float3 o = localTo(b.V, b.Tx, b.Nx, b.Zx);
        float eta = b.xb.x;
        r.so = o.x; r.co = cosFromSin(r.so); r.phiO = atan2(o.z, o.y);
        float ct = cosFromSin(r.so / eta), sgo = b.xb.y, cgo = cosFromSin(sgo), sgt = sgo * r.co / sqrt(eta * eta - r.so * r.so), cgt = cosFromSin(sgt), c;
        r.go = asin(clamp(sgo, -1, 1)); r.gt = asin(clamp(sgt, -1, 1));
        float3 T = exp(-b.xs * (2 * cgt / ct));
        float f = fresnelDielectric(r.co * cgo, eta, c);
        float3 k = sqr(1 - f) * T;
        r.A[0] = f; r.A[1] = k; k *= T * f; r.A[2] = k; k *= safeDiv(T * f, 1 - T * f); r.A[3] = k;
        float sum = 0;
        for (uint i = 0; i < 4; i++) { r.E[i] = lum(r.A[i]); sum += r.E[i]; }
        for (uint i = 0; i < 4; i++) r.E[i] = safeDiv(r.E[i], sum);
        float s1 = sin(b.xa.w), c1 = cosFromSin(s1), s2 = 2 * s1 * c1, c2 = c1 * c1 - s1 * s1, s4 = 2 * s2 * c2, c4 = c2 * c2 - s2 * s2;
        r.ang[0] = r.so * c2 - r.co * s2; r.ang[1] = abs(r.co * c2 + r.so * s2);
        r.ang[2] = r.so * c1 + r.co * s1; r.ang[3] = abs(r.co * c1 - r.so * s1);
        r.ang[4] = r.so * c4 + r.co * s4; r.ang[5] = abs(r.co * c4 - r.so * s4);
        return r;
    }
    float3 eval(Bsdf b, float si, float phi, out float pdf)
    {
        float ci = cosFromSin(si), v = b.xa.x, k = longitudinal(si, ci, so, co, 4 * v) / TWO_PI;
        float3 F = A[3] * k;
        pdf = E[3] * k;
        for (uint i = 0; i < 3; i++) {
            k = longitudinal(si, ci, ang[2 * i], ang[2 * i + 1], i == 0 ? b.xa.z : i == 1 ? 0.25 * v : 4 * v) * azimuthal(phi, i, b.xa.y, go, gt);
            F += A[i] * k; pdf += E[i] * k;
        }
        return F;
    }
}
float3 chiangSample(Bsdf b, float pick, float2 u, out bool reflect_)
{
    Chiang k = Chiang.create(b);
    uint p = 0;
    for (; p < 3; p++) { if (pick < k.E[p]) break; pick -= k.E[p]; }
    pick = max(safeDiv(pick, k.E[p]), 1e-5);
    float v = b.xa.x * (p == 1 ? 0.25 : p >= 2 ? 4.0 : 1.0), so = p < 3 ? k.ang[2 * p] : k.so, co = p < 3 ? k.ang[2 * p + 1] : k.co;
    float f = 1 + v * log(pick + (1 - pick) * exp(-2 / v)), si = -f * so + cosFromSin(f) * cos(TWO_PI * u.y) * co, ci = cosFromSin(si), s = b.xa.y, phi;
    if (p < 3) { float c = logisticCdf(-PI, s); phi = 2 * float(p) * k.gt - 2 * k.go + float(p) * PI + clamp(-s * log(1 / (u.x * (1 - 2 * c) + c) - 1), -PI, PI); }
    else phi = TWO_PI * u.x;
    phi += k.phiO;
    reflect_ = p == 0;
    return b.Tx * si + (b.Nx * cos(phi) + b.Zx * sin(phi)) * ci;
}

// Huang hair ---------------------------------------------------------------------------------
// Nx, Tx, Zx: local frame, y along the hair. xs: absorption, xa: roughness, tilt, ior, aspect. xb: h, half pixel, eccentricity, radius. xc: R, TT, TRT.
float hgCos(float3 w) { return safeSqrt(w.x * w.x + w.z * w.z); }
float2 hgPhi(float3 w) { return float2(w.x, w.z) / hgCos(w); }
float hgToPhi(float g, float b) { return b == 1 ? g : atan2(b * sin(g), cos(g)); }
float hgGamma(float h, float b, float3 wi) { return b == 1 ? -asin(clamp(h, -1, 1)) : atan2(wi.z, -b * wi.x) - acos(clamp(-h, -1, 1)); }
float hgPhiToH(float p, float b, float3 wi)
{
    if (b == 1) return -sin(p);
    float g = atan2(sin(p), b * cos(p)); float2 k = hgPhi(wi);
    return -k.y * sin(g) + b * k.x * cos(g);
}
float hgJacobian(float2 k, float g, float b) { return b == 1 ? safeDiv(1, cos(g)) : safeDiv(1, k.y * cos(g) + b * k.x * sin(g)); }
float2 hgPoint(float g, float b) { return float2(sin(g), b * cos(g)); }
float3 hgDir(float t, float g, float b)
{
    float sp = sin(g), cp = cos(g);
    if (b != 1 && abs(cp) >= 1e-6) { float t2 = b * sp / cp; cp = sign(cp) / sqrt(t2 * t2 + 1); sp = cp * t2; }
    return float3(sp * cos(t), sin(t), cp * cos(t));
}
float hgArc(float e2, float g) { return e2 == 0 ? 1 : sqrt(1 - e2 * sqr(sin(g))); }
float hgEnergy(float mu, float rough, float ior) { return 1 / lut(ior < 1 ? LUT_GLASS_INV_E : LUT_GLASS_E, rough, safeSqrt(mu), sqrt(abs((ior - 1) / (ior + 1))), float3(32, 32, 32)); }
float3 hgHalf(float a, float3 w, float3 m, float2 u)
{
    float3 X, Y; basis(m, X, Y);
    float3 h = sampleVndf(localTo(w, X, Y, m), a, a, u);
    return X * h.x + Y * h.y + m * h.z;
}
bool hgSees(float3 v, float3 m, float3 h) { return dot(v, h) > 0 && dot(v, m) > 0; }
float hgG(float a2, float i, float o) { return 1 / (1 + ggxLambda(a2, i) + ggxLambda(a2, o)); }
float hgGo(float a2, float i, float o) { float l = ggxLambda(a2, i); return (1 + l) / (1 + l + ggxLambda(a2, o)); }
float3 hgRefract(float3 i, float3 n, float ct, float ie) { return (ie * dot(n, i) + ct) * n - ie * i; }     // ct is negative.
float hgFresnel(float c, float eta, out float ct) { float t; float F = fresnelDielectric(abs(c), eta, t); ct = -t; return F; }
float3 hgResidual(float T, float R, float3 A) { float Ta = max(1 - R, 1e-5); return T * R * R * Ta * A * A * A / (1 - A * (1 - Ta)); }

float3 huangEval(Bsdf b, float3 L)
{
    float3 wi = localTo(b.V, b.Nx, b.Tx, b.Zx), wo = localTo(L, b.Nx, b.Tx, b.Zx);
    float a = b.xa.x, tilt = b.xa.y, eta = b.xa.z, asp = b.xa.w, e2 = b.xb.z, r = b.xb.w, a2 = a * a, sr = sqrt(a), ie = 1 / eta, tt = tan(tilt);
    if (tt * wo.y / hgCos(wo) < -1) return 0;
    float ha = -tt * wi.y / hgCos(wi);
    if (ha > 1) return 0;
    float span = acos(max(ha, 0)), pi_ = asp == 1 ? 0 : atan2(wi.x, wi.z);
    float2 h = float2(hgPhiToH(pi_ + span, asp, wi), hgPhiToH(pi_ - span, asp, wi));
    float dh = 2;
    if (r > b.xb.y) {
        float2 n = float2(max(-r, b.xb.x - b.xb.y), min(r, b.xb.x + b.xb.y));
        dh = (n.y - n.x) / r;
        h = float2(max(h.x, n.x), min(h.y, n.y));
    }
    h = clamp(h / r, -0.999, 0.999);
    if (h.x >= h.y) return 0;
    float2 k = hgPhi(wi);
    float range = h.y - h.x;
    uint state = hash(asuint(L.x) ^ asuint(L.y) * 31 ^ asuint(b.V.z) * 131 ^ asuint(b.xb.x));
    float3 S = 0;
    if (b.xc.x > 0) {
        float3 wh = normalize(wi + wo);
        int n = 2 * int(ceil(range / (a * 0.7) * 0.5));
        float res = range / float(n), sum = 0;
        for (int i = 0; i <= n; i++) {
            float g = hgGamma(h.x + float(i) * res, asp, wi);
            float3 m = hgDir(tilt, g, asp), m0 = float3(m.x, 0, m.z);
            if (!hgSees(wi, m0, wh) || !hgSees(wo, m0, wh)) continue;
            float c = dot(m, wi);
            sum += ((i == 0 || i == n) ? 0.5 : float(i % 2 + 1)) * hgJacobian(k, g, asp) * ggxD(a2, dot(m, wh)) * hgG(a2, c, dot(m, wo)) * hgArc(e2, g) * hgEnergy(c, sr, eta);
        }
        float ct;
        S += b.xc.x * 0.25 * fresnelDielectric(abs(dot(wi, wh)), eta, ct) * sum * (2.0 / 3.0) * res;
    }
    if (b.xc.y > 0 || b.xc.z > 0) {
        int n = 2 * int(ceil(range / (a * 0.8) * 0.5));
        float res = range / float(n);
        float3 St = 0, Sr = 0;
        for (int i = 0; i <= n; i++) {
            float g = hgGamma(h.x + float(i) * res, asp, wi), ct, ct2;
            float3 m = hgDir(tilt, g, asp), m0 = hgDir(0, g, asp);
            float2 u1 = float2(randHash(state), randHash(state));
            float3 h1 = hgHalf(a, wi, m, u1);
            float ch = dot(wi, h1);
            if (!(ch > 0)) continue;
            float cm = dot(wi, m), T1 = 1 - hgFresnel(ch, eta, ct), s1 = hgEnergy(cm, sr, eta);
            float3 wt = hgRefract(wi, h1, ct, ie);
            float pt = atan2(wt.x, wt.z), gt = 2 * hgToPhi(pt, asp) - g;
            float3 mt = hgDir(-tilt, gt, asp), mt0 = hgDir(0, gt, asp);
            float co1 = dot(-wt, m), ci2 = dot(-wt, mt), G1 = hgGo(a2, cm, co1);
            if (!hgSees(wi, m, h1) || !hgSees(-wt, m, h1) || !hgSees(wi, m0, h1) || !hgSees(-wt, m0, h1)) continue;
            float w = ((i == 0 || i == n) ? 0.5 : float(i % 2 + 1)) * hgJacobian(k, g, asp);
            float3 At = exp(b.xs / hgCos(wt) * (asp == 1 ? 2 * cos(g - pt) : -length(hgPoint(g, asp) - hgPoint(gt + PI, asp))));
            float s2 = hgEnergy(ci2, sr, ie);
            if (b.xc.y > 0 && dot(wo, wt) >= ie - 1e-5) {
                float3 h2 = -wt + ie * wo; float il = 1 / length(h2); h2 *= il;
                float cmh = dot(mt, h2);
                if (cmh >= 0) {
                    float chi = dot(-wt, h2), cho = dot(-wo, h2);
                    float3 v = w * T1 * s1 * (1 - hgFresnel(chi, ie, ct2)) * s2 * ggxD(a2, cmh) * G1 * hgG(a2, ci2, dot(-wo, mt)) * At / co1 * cm * chi * cho * il * il;
                    if (all(isfinite(v))) St += b.xc.y * v * hgArc(e2, gt);
                }
            }
            if (b.xc.z > 0) {
                float2 u2 = float2(randHash(state), randHash(state));
                float3 h2 = hgHalf(a, -wt, mt, u2);
                float chi = dot(-wt, h2);
                if (!(chi > 0)) continue;
                float R2 = hgFresnel(chi, ie, ct2);
                float3 wr = -(wt - 2 * dot(wt, h2) * h2);
                if (dot(-wr, wo) < ie - 1e-5) { Sr += w * hgResidual(T1, R2, At); continue; }
                if (!hgSees(-wt, mt, h2) || !hgSees(-wr, mt, h2) || !hgSees(-wt, mt0, h2) || !hgSees(-wr, mt0, h2)) continue;
                float pr = atan2(wr.x, wr.z), gr = g - 2 * (hgToPhi(pt, asp) - hgToPhi(pr, asp)) + PI;
                float3 mr = hgDir(-tilt, gr, asp), mr0 = hgDir(0, gr, asp), h3 = wr + ie * wo;
                float il = 1 / length(h3); h3 *= il;
                float cmh = dot(mr, h3);
                Sr += w * hgResidual(T1, R2, At);
                if (cmh < 0 || !hgSees(wr, mr, h3) || !hgSees(-wo, mr, h3) || !hgSees(wr, mr0, h3) || !hgSees(-wo, mr0, h3)) continue;
                float ch3 = dot(h3, wr), co3 = dot(h3, -wo), ci3 = dot(mr, wr), co2 = dot(mt, -wr);
                float3 Ar = exp(b.xs / hgCos(wr) * -(asp == 1 ? 2 * abs(cos(pr - gt)) : length(hgPoint(gr, asp) - hgPoint(gt, asp))));
                float3 v = w * T1 * s1 * R2 * s2 * (1 - hgFresnel(ch3, ie, ct2)) * hgEnergy(ci3, sr, ie) * ggxD(a2, cmh) * G1 * hgGo(a2, ci2, co2) * hgG(a2, ci3, dot(mr, -wo)) * At * Ar / (co1 * co2) * cm * ci2 * ch3 * co3 * il * il;
                if (all(isfinite(v))) St += b.xc.z * v * hgArc(e2, gr);
            }
        }
        S += (St * ie * ie + Sr * longitudinal(wi.y, hgCos(wi), wo.y, hgCos(wo), 4 * a) / TWO_PI * (2 / PI)) * (2.0 / 3.0) * res;
    }
    return S / (hgCos(wi) * dh);
}
bool huangSample(Bsdf b, float pick, float2 u, out float3 L, out float3 weight)
{
    L = 0; weight = 0;
    float3 wi = localTo(b.V, b.Nx, b.Tx, b.Zx);
    float a = b.xa.x, tilt = b.xa.y, eta = b.xa.z, asp = b.xa.w, a2 = a * a, sr = sqrt(a), ie = 1 / eta, ct, ct2, ct3;
    uint s = hash(asuint(u.x) ^ asuint(u.y) * 31 ^ asuint(pick) * 131);
    float g = hgGamma(b.xb.w > b.xb.y ? b.xb.x / b.xb.w : u.y * 2 - 1, asp, wi);
    float3 m0 = hgDir(0, g, asp), m = float3(m0.x * cos(tilt), sin(tilt), m0.z * cos(tilt));
    float cm = dot(m, wi);
    if (cm < 0 || dot(m0, wi) < 0) return false;
    float2 q = float2(u.x, randHash(s));
    float3 h1 = hgHalf(a, wi, m, q), wr = 2 * dot(wi, h1) * h1 - wi;
    if (!hgSees(wi, m0, h1)) return false;
    float R1 = hgFresnel(dot(wi, h1), eta, ct), s1 = hgEnergy(cm, sr, eta);
    float R = b.xc.x * R1 * s1 * (hgSees(wr, m0, h1) ? 1 : 0) * hgGo(a2, cm, dot(m, wr));
    float3 wt = hgRefract(wi, h1, ct, ie);
    float pt = atan2(wt.x, wt.z), gt = 2 * hgToPhi(pt, asp) - g;
    float3 mt = hgDir(-tilt, gt, asp), mt0 = hgDir(0, gt, asp);
    q = float2(randHash(s), randHash(s));
    float3 h2 = hgHalf(a, -wt, mt, q), wtr = 2 * dot(wt, h2) * h2 - wt, wtt = 0, wtrt = 0, res = 0, TT = 0, TRT = 0, TRRT = 0;
    float ci2 = dot(-wt, mt);
    if (ci2 > 0 && hgSees(-wt, m0, h1) && hgSees(-wt, mt0, h2)) {
        float3 At = exp(b.xs / hgCos(wt) * (asp == 1 ? 2 * cos(pt - g) : -length(hgPoint(g, asp) - hgPoint(gt + PI, asp))));
        float R2 = hgFresnel(dot(-wt, h2), ie, ct2), T1 = (1 - R1) * s1 * hgGo(a2, cm, dot(m, -wt)), T2 = 1 - R2, s2 = hgEnergy(ci2, sr, ie);
        wtt = hgRefract(-wt, h2, ct2, eta);
        if (dot(mt, -wtt) > 0 && T2 > 0 && hgSees(-wtt, mt0, h2)) TT = b.xc.y * T1 * At * T2 * s2 * hgGo(a2, ci2, dot(mt, -wtt));
        float pr = atan2(wtr.x, wtr.z), gr = g - 2 * (hgToPhi(pt, asp) - hgToPhi(pr, asp)) + PI;
        float3 mr = hgDir(-tilt, gr, asp);
        q = float2(randHash(s), randHash(s));
        float3 h3 = hgHalf(a, wtr, mr, q);
        float R3 = hgFresnel(dot(wtr, h3), ie, ct3), ci3 = dot(mr, wtr), T3 = 1 - R3;
        wtrt = hgRefract(wtr, h3, ct3, eta);
        if (ci3 > 0) {
            float3 Ar = exp(b.xs / hgCos(wtr) * -(asp == 1 ? 2 * abs(cos(pr - gt)) : length(hgPoint(gt, asp) - hgPoint(gr, asp))));
            float3 TR = T1 * R2 * s2 * At * Ar * hgEnergy(ci3, sr, ie) * hgGo(a2, ci2, dot(mt, -wtr));
            if (T3 > 0 && hgSees(wtr, float3(mr.x, 0, mr.z), h3) && hgSees(-wtrt, float3(mr.x, 0, mr.z), h3)) TRT = b.xc.z * TR * T3 * hgGo(a2, ci3, dot(mr, -wtrt));
            float x = max(randHash(s), 1e-5), f = 1 + 4 * a * log(x + (1 - x) * exp(-0.5 / a)), so = -f * wi.y + cosFromSin(f) * cos(TWO_PI * randHash(s)) * hgCos(wi), co = cosFromSin(so), ph = TWO_PI * randHash(s);
            res = float3(sin(ph) * co, so, cos(ph) * co);
            float3 A = sqrt(At * Ar); float Ta = max(0.5 * (T2 + T3), 1e-5);
            TRRT = TR * R3 * A * Ta / (1 - A * (1 - Ta)) * hgGo(a2, ci3, dot(mr, 2 * dot(wtr, h3) * h3 - wtr));
        }
    }
    float tt = avg(TT), trt = avg(TRT), trrt = avg(TRRT), sum = R + tt + trt + trrt;
    if (!(sum > 0)) return false;
    pick *= sum;
    float3 o;
    if (pick < R) { o = wr; weight = sum; }
    else if (pick < R + tt) { o = wtt; weight = TT / tt * sum; }
    else if (pick < R + tt + trt) { o = wtrt; weight = TRT / trt * sum; }
    else { o = res; weight = TRRT / trrt * sum; }
    L = b.Nx * o.x + b.Tx * o.y + b.Zx * o.z;
    return all(isfinite(weight));
}

// All extra lobes ----------------------------------------------------------------------------

float toonShape(Bsdf b, float angle)
{
    if (angle < b.xa.x) return 1;
    return angle < b.xa.x + b.xa.y ? 1 - (angle - b.xa.x) / b.xa.y : 0;
}
float2 hairAngles(Bsdf b, float tr) { return float2(atan(((PI / 2 + tr) * 0.5 - b.xa.z) / b.xa.x), atan(((-PI / 2 + tr) * 0.5 - b.xa.z) / b.xa.x)); }
float hairPdf(Bsdf b, float ti, float tr, float phi)
{
    float r1 = b.xa.x, r2 = b.xa.y, ct = cos(ti);
    if (PI / 2 - abs(ti) < 0.001) return 0;
    float2 k = hairAngles(b, tr);
    float t = (ti + tr) * 0.5 - b.xa.z, th = r1 / (2 * (t * t + r1 * r1) * (k.x - k.y) * ct);
    if (b.xt == X_HAIR_R) return cos(min(abs(phi) / r2, PI) * 0.5) * 0.25 / r2 * th;
    float p = PI - abs(phi);
    return r2 / (2 * atan(PI / 2 / r2) * (p * p + r2 * r2)) * th;
}
float thinGgx(float a, float ni, float3 N, float3 V, float3 L, out float pdf)
{
    pdf = 0;
    float no = dot(N, L);
    if (ni <= 0 || no <= 0 || a * a <= SINGULAR) return 0;
    float a2 = a * a, li = ggxLambda(a2, ni), k = ggxD(a2, dot(N, normalize(V + L))) * 0.25 / ni;
    pdf = k / (1 + li);
    return k / (1 + li + ggxLambda(a2, no));
}

// Value (with cosine) and density. Direct light uses the diffuse passes for toon and velvet.
float3 extraEval(Bsdf b, float3 L, out float pdf)
{
    pdf = 0;
    float3 N = b.Nx;
    switch (b.xt) {
        case X_TOON: case X_TOON_GLOSSY: {
            float nl = dot(N, L), ni = dot(N, b.V);
            if (nl <= 0 || (b.xt == X_TOON_GLOSSY && ni <= 0)) return 0;
            float ang = acos(clamp(b.xt == X_TOON ? nl : dot(2 * ni * N - b.V, L), 0, 1)), mx = min(b.xa.x + b.xa.y, PI / 2);
            if (ang >= mx) return 0;
            pdf = 1 / (TWO_PI * (1 - cos(mx)));
            return b.wx * (pdf * toonShape(b, ang));
        }
        case X_HAIR_R: case X_HAIR_T: {
            if ((dot(N, L) < 0) != (b.xt == X_HAIR_T)) return 0;
            float iz = dot(b.Tx, b.V), oz = dot(b.Tx, L);
            float c = dot(safeNormalize(L - b.Tx * oz), safeNormalize(b.V - b.Tx * iz));
            if (b.xt == X_HAIR_R && c < 0) return 0;
            pdf = hairPdf(b, PI / 2 - acos(clamp(oz, -1, 1)), PI / 2 - acos(clamp(iz, -1, 1)), acos(clamp(c, -1, 1)));
            return b.wx * pdf;
        }
        case X_VELVET: {
            float ni = dot(N, b.V), no = dot(N, L);
            if (ni <= 0 || no <= 0) return 0;
            float3 H = normalize(b.V + L);
            float nh = dot(N, H), hi = abs(dot(b.V, H));
            pdf = 0.5 * INV_PI;
            if (!(abs(nh) < 1 - 1e-5 && hi > 1e-5)) return 0;
            float q = max(nh / hi, 1e-5), s2 = 1 - nh * nh, D = exp(-nh * nh / s2 * b.xa.x) * b.xa.x * INV_PI / (s2 * s2);
            return b.wx * (0.25 * D * min(1, min(2 * abs(q * ni), 2 * abs(q * no))) / ni);
        }
        case X_CHIANG: {
            Chiang k = Chiang.create(b);
            float3 l = localTo(L, b.Tx, b.Nx, b.Zx);
            return b.wx * k.eval(b, l.x, atan2(l.z, l.y) - k.phiO, pdf);
        }
        case X_HUANG: pdf = 1; return b.wx * huangEval(b, L);
        case X_THIN: {
            float ni = dot(N, b.V), pr = avg(b.wx) / max(avg(b.wx + b.xs), 1e-20), f;
            bool t = dot(N, L) < 0;
            f = thinGgx(t ? b.xa.y : b.xa.x, ni, N, b.V, t ? L - 2 * dot(L, N) * N : L, pdf);
            pdf *= t ? 1 - pr : pr;
            return (t ? b.xs : b.wx) * f;
        }
    }
    return 0;
}

// Direction, lobe flags and for singular or presampled lobes the weight.
Sampled extraSample(Bsdf b, float pick, float2 u)
{
    Sampled s = {};
    float3 N = b.Nx, X, Y;
    switch (b.xt) {
        case X_TOON: case X_TOON_GLOSSY: {
            float ni = dot(N, b.V), k = 1 - cos(min(b.xa.x + b.xa.y, PI / 2));
            if (b.xt == X_TOON_GLOSSY) { if (ni <= 0) return s; N = 2 * ni * N - b.V; }
            float2 d = sampleDisk(u);
            float r2 = dot(d, d);
            basis(N, X, Y);
            d *= safeSqrt(k * (2 - k * r2));
            s.L = normalize(X * d.x + Y * d.y + N * (1 - r2 * k));
            s.lobe = b.xt == X_TOON ? LOBE_DIFFUSE : LOBE_GLOSSY;
            if (dot(b.Ng, s.L) <= 0) s.lobe = 0;
            return s;
        }
        case X_HAIR_R: case X_HAIR_T: {
            float iz = dot(b.Tx, b.V), tr = PI / 2 - acos(clamp(iz, -1, 1)), phi;
            float3 y = safeNormalize(b.V - b.Tx * iz), x = cross(y, b.Tx);
            float2 k = hairAngles(b, tr);
            float ti = 2 * (b.xa.x * tan(u.x * (k.x - k.y) + k.y) + b.xa.z) - tr;
            if (b.xt == X_HAIR_R) phi = 2 * asin(clamp(1 - 2 * u.y, -1, 1)) * b.xa.y;
            else phi = b.xa.y * tan(2 * atan(PI / 2 / b.xa.y) * (u.y - 0.5)) + PI;
            s.L = y * (cos(phi) * cos(ti)) - x * (sin(phi) * cos(ti)) + b.Tx * sin(ti);
            s.pdf = abs(hairPdf(b, ti, tr, b.xt == X_HAIR_R ? phi : phi > PI ? TWO_PI - phi : phi));
            s.weight = b.wx;
            s.lobe = s.pdf > 0 ? LOBE_GLOSSY | (b.xt == X_HAIR_T ? LOBE_TRANSMIT : 0) : 0;
            return s;
        }
        case X_VELVET: {
            float z = u.x, r = safeSqrt(1 - z * z);
            basis(N, X, Y);
            s.L = X * (r * cos(TWO_PI * u.y)) + Y * (r * sin(TWO_PI * u.y)) + N * z;
            s.lobe = dot(b.Ng, s.L) > 0 ? LOBE_DIFFUSE : 0;
            return s;
        }
        case X_CHIANG: {
            bool refl;
            s.L = chiangSample(b, pick, u, refl);
            s.lobe = LOBE_GLOSSY | (refl ? 0 : LOBE_TRANSMIT);
            return s;
        }
        case X_HUANG:
            if (!huangSample(b, pick, u, s.L, s.weight)) return s;
            s.weight *= b.wx; s.pdf = 1; s.lobe = LOBE_GLOSSY;
            return s;
        case X_THIN: {
            float ni = dot(N, b.V), pr = avg(b.wx) / max(avg(b.wx + b.xs), 1e-20);
            if (ni <= 0) return s;
            bool t = pick >= pr;
            float a = t ? b.xa.y : b.xa.x;
            s.lobe = LOBE_GLOSSY | (t ? LOBE_TRANSMIT : 0);
            if (a * a <= SINGULAR) {
                s.lobe |= LOBE_SINGULAR;
                s.L = t ? -b.V : 2 * ni * N - b.V;
                s.weight = t ? b.xs / (1 - pr) : b.wx / pr;
                s.pdf = 1e6;
                return s;
            }
            basis(N, X, Y);
            float3 h = sampleVndf(float3(dot(X, b.V), dot(Y, b.V), ni), a, a, u), H = X * h.x + Y * h.y + N * h.z;
            s.L = 2 * dot(H, b.V) * H - b.V;
            if (dot(N, s.L) <= 0) { s.lobe = 0; return s; }
            if (t) s.L -= 2 * dot(s.L, N) * N;
            if ((dot(b.Ng, s.L) < 0) != t) s.lobe = 0;
            return s;
        }
    }
    return s;
}

Bsdf toonBsdf(Ctx c, uint flags, float3 color, float size, float smooth, float3 N, bool glossy)
{
    Bsdf b = nullBsdf(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
    if (glossy && !causticsReflective(c)) return b;
    b.xt = glossy ? X_TOON_GLOSSY : X_TOON;
    b.Nx = safeNormalize(N, c.N);
    b.xa = float4(clamp(size, 1e-5, 1) * (PI / 2), saturate(smooth) * (PI / 2), 0, 0);
    b.wx = color; b.px = avg(abs(color));
    return b;
}
Bsdf velvetBsdf(Ctx c, float3 color, float sigma, float3 N)
{
    Bsdf b = nullBsdf(c);
    b.xt = X_VELVET; b.Nx = safeNormalize(N, c.N);
    b.xa.x = 1 / sqr(max(saturate(sigma), 0.01));
    b.wx = color; b.px = avg(abs(color));
    return b;
}

// Direction along a hair, or along V of the UV map on a mesh.
float3 strandTangent(Ctx c)
{
    Tri t = gTris[c.tri];
    float3 T = t.e1;
    if ((t.mat & PRIM_CURVE) == 0) {
        float2 a = t.uv1 - t.uv0, b = t.uv2 - t.uv0;
        float det = a.x * b.y - a.y * b.x;
        T = det != 0 ? (t.e2 * a.x - t.e1 * b.x) / det : t.e2;
    }
#if HAS_INSTANCES
    if ((t.mat & PRIM_LOCAL) != 0) T = toWorldDir(c.obj, T);
#endif
    return safeNormalize(T, float3(0, 0, 1));
}
Bsdf hairBsdf(Ctx c, uint flags, float3 color, float offset, float r1, float r2, float3 T, bool hasT, bool transmit)
{
    Bsdf b = nullBsdf(c);
    b.bumpCorrection = (flags & MAT_BUMP_CORRECTION) != 0;
    b.xt = transmit ? X_HAIR_T : X_HAIR_R;
    b.Nx = c.N;
    b.Tx = hasT ? safeNormalize(T, float3(0, 0, 1)) : strandTangent(c);
    bool curve = (gTris[c.tri].mat & PRIM_CURVE) != 0;
    b.xa = float4(clamp(r1, 0.001, 1), clamp(r2, 0.001, 1), hasT || curve ? -offset : 0, 0);
    b.wx = color; b.px = avg(abs(color));
    return b;
}
float hairScale(float x) { return (((((0.245 * x) + 5.574) * x - 10.73) * x + 2.532) * x - 0.215) * x + 5.969; }
float3 hairSigma(float3 color, float rough) { return sqr(log(max(color, 1e-10)) / hairScale(rough)); }

struct HairParams
{
    float3 color, tint, absorption;
    float melanin, redness, aspect, roughness, radial, coat, ior, offset, randomColor, randomRoughness, random, R, TT, TRT;
    uint coloring;      // 0 color, 1 melanin, 2 absorption.
}
Bsdf principledHair(Ctx c, uint flags, HairParams p, bool huang)
{
    Bsdf b = nullBsdf(c);
    float fr = 1 + 2 * (p.random - 0.5) * p.randomRoughness, rough = p.roughness * fr, radial = huang ? rough : p.radial * fr;
    if (p.coloring == 2) b.xs = p.absorption;
    else if (p.coloring == 0) b.xs = hairSigma(p.color, radial);
    else {
        float m = p.melanin * (1 + 2 * (p.random - 0.5) * saturate(p.randomColor));
        m = -log(max(1 - m, 0.0001));
        b.xs = m * (1 - p.redness) * float3(0.506, 0.841, 1.653) + m * p.redness * float3(0.343, 0.733, 1.924) + hairSigma(p.tint, radial);
    }
    float3 X = strandTangent(c);
    bool curve = (gTris[c.tri].mat & PRIM_CURVE) != 0;
    b.wx = 1; b.px = 1;
    if (!huang) {
        float3 Y = safeNormalize(cross(X, c.I)), Z = safeNormalize(cross(X, Y));
        float v = clamp(rough, 0.001, 1), s = clamp(radial, 0.001, 1), m0 = clamp((1 - saturate(p.coat)) * v, 0.001, 1);
        b.xt = X_CHIANG;
        b.Tx = X; b.Nx = Y; b.Zx = Z;
        b.xa = float4(sqr(0.726 * v + 0.812 * v * v + 3.7 * pow(v, 20)), (0.265 * s + 1.194 * s * s + 5.372 * pow(s, 22)) * 0.626657069, sqr(0.726 * m0 + 0.812 * m0 * m0 + 3.7 * pow(m0, 20)), -p.offset);
        b.xb = float4(p.ior, clamp(dot(cross(c.Ng, X), Z), -1, 1), 0, 0);
        return b;
    }
    b.xc = max(float3(p.R, p.TT, p.TRT), 0);
    if (all(b.xc == 0)) return nullBsdf(c);
    float3 N = safeNormalize(cross(X, c.I)), Z;
    float h = -dot(N, c.N), asp = p.aspect;
    if (asp != 1 && curve) {
        N = strandNormal(c);
        N = safeNormalize(cross(X, safeNormalize(cross(N, X))));
        if (asp > 1) { asp = 1 / asp; N = safeNormalize(cross(safeNormalize(cross(X, N)), X)); }
    } else asp = curve ? 1 : asp;
    if (all(N == 0)) basis(X, Z, N); else Z = safeNormalize(cross(N, X));
    b.xt = X_HUANG;
    b.Nx = N; b.Tx = X; b.Zx = Z;
    float3 I = localTo(c.I, N, X, Z);
    float e2 = 1 - asp * asp, r = e2 == 0 ? 1 : sqrt(1 - e2 * I.x * I.x / (I.x * I.x + I.z * I.z));
    if (abs(h) >= r) h = sign(h) * r * 0.999;
    b.xa = float4(clamp(rough, 0.001, 1), -p.offset, p.ior, asp);
    b.xb = float4(h, c.ray == RAY_CAMERA && c.radius > 0 ? 0.5 * footprint(c) / c.radius : 1, e2, r);
    return b;
}
#endif

// Thin walls ---------------------------------------------------------------------------------

// Reflected and transmitted light of a thin sheet of glass, with reflections inside it.
void thinGlass(float c, float ior, float3 tintR, float3 tintT, float filmT, float filmN, bool reflective, bool refractive, out float3 R, out float3 T)
{
    float ct;
    float F = fresnelDielectric(c, ior, ct), F0 = f0FromIor(ior);
    float3 f0 = saturate(F0 * tintR), r = lerp(f0, float3(1), saturate((F - F0) / (1 - F0))), r2 = r;
#if HAS_THIN_FILM
    if (filmT > 0.1) { r = filmSchlick(filmT, filmN, ior, f0, c); r2 = filmSchlick(filmT, filmN / ior, 1 / ior, f0, ct); }
#endif
    float3 k = ct > 0 ? pow(max(tintT, 1e-10), 1 / ct) : float3(0), t = 1 - r, t2 = 1 - r2;
    if (!reflective) r = r2 = 0;
    if (!refractive) t = t2 = 0;
    T = safeDiv(k * t * t2, 1 - sqr(r2 * k));
    R = r + T * r2 * k;
}
float thinAlpha(float a, float ior) { return saturate(a * 3.4 * (ior - 1) * sqr(ior - 0.5) / (ior * ior * ior)); }
// Smooth thin glass lets other rays than those of the camera pass, see opacity() in NodeCompiler.cpp.
float3 thinPass(Ctx c, float3 base, float metallic, float transmission, float rough, float ior, float3 N, float3 tint, float filmT, float filmN)
{
    float a = thinAlpha(sqr(saturate(rough)), max(ior, 1e-5));
    if (c.ray == RAY_CAMERA || a * a > SINGULAR) return 0;
    float3 R, T;
    thinGlass(saturate(dot(c.I, safeNormalize(N, c.N))), max(ior, 1e-5), max(tint, 0), saturate(base), filmT, max(filmN, 1e-5), causticsReflective(c), causticsRefractive(c), R, T);
    return T * saturate(transmission) * (1 - saturate(metallic));
}
