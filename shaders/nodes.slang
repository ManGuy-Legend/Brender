// Functions behind Blender's shader nodes. Generated material code calls these.

float P_(uint base, uint i) { return gParams[base + i]; }

float3 srgbToLinear(float3 c) { return select(c < 0.04045, max(c, 0) / 12.92, pow((max(c, 0) + 0.055) / 1.055, 2.4)); }

// Images. mode bits: 1 decode sRGB, 2 clip outside, 4 un-premultiply, 8 cubic, 16 UDIM tiles.
float4 texFetch(uint tex, uint samp, uint mode, float2 uv)
{
    if ((mode & 8) == 0) return tex2D(tex).SampleLevel(gSamplers[samp], uv, 0);
    // B-spline of 16 pixels from four linear lookups.
    float w, h;
    tex2D(tex).GetDimensions(w, h);
    float2 size = float2(w, h), p = uv * size - 0.5, i = floor(p), f = p - i, f2 = f * f, f3 = f2 * f;
    float2 a = (1 - f) * (1 - f) * (1 - f) / 6, b = (3 * f3 - 6 * f2 + 4) / 6, d = f3 / 6, c = 1 - a - b - d;
    float2 g0 = a + b, g1 = c + d, h0 = (i - 0.5 + b / g0) / size, h1 = (i + 1.5 + d / g1) / size;
    return g0.y * (g0.x * tex2D(tex).SampleLevel(gSamplers[samp], h0, 0) + g1.x * tex2D(tex).SampleLevel(gSamplers[samp], float2(h1.x, h0.y), 0))
         + g1.y * (g0.x * tex2D(tex).SampleLevel(gSamplers[samp], float2(h0.x, h1.y), 0) + g1.x * tex2D(tex).SampleLevel(gSamplers[samp], h1, 0));
}
float4 texImage(uint tex, uint samp, uint mode, float2 uv)
{
#if HAS_TILES
    if ((mode & 16) != 0) {     // tex: list of the number of tiles, then number and texture of each.
        int2 t = int2(floor(uv));
        uint n = uint(gRamps[tex].x), i = 0;
        if (any(t < 0) || t.x > 9) return 0;
        while (i < n && uint(gRamps[tex + 1 + i].x) != uint(1001 + t.x + 10 * t.y)) i++;
        if (i == n) return float4(1, 0, 1, 1);
        tex = uint(gRamps[tex + 1 + i].y);
        uv -= float2(t);
    }
#endif
    if ((mode & 2) != 0 && (any(uv < 0) || any(uv >= 1))) return 0;
    float4 c = texFetch(tex, samp, mode, uv);
    if ((mode & 4) != 0 && c.w != 0 && c.w != 1) c.xyz /= c.w;
    if ((mode & 1) != 0) c.xyz = srgbToLinear(c.xyz);
    return c;
}
float4 texBox(uint tex, uint samp, uint mode, float3 p, float3 n, float blend)
{
    n = abs(n); n /= max(n.x + n.y + n.z, 1e-20);
    float3 w = 0;
    float limit = 0.5 * (1 + blend);
    if (n.x > limit * (n.x + n.y) && n.x > limit * (n.x + n.z)) w.x = 1;
    else if (n.y > limit * (n.x + n.y) && n.y > limit * (n.y + n.z)) w.y = 1;
    else if (n.z > limit * (n.x + n.z) && n.z > limit * (n.y + n.z)) w.z = 1;
    else if (blend > 0) {
        if (n.z < (1 - limit) * (n.y + n.x)) { w.x = saturate((n.x / (n.x + n.y) - 0.5 * (1 - blend)) / blend); w.y = 1 - w.x; }
        else if (n.x < (1 - limit) * (n.y + n.z)) { w.y = saturate((n.y / (n.y + n.z) - 0.5 * (1 - blend)) / blend); w.z = 1 - w.y; }
        else if (n.y < (1 - limit) * (n.x + n.z)) { w.x = saturate((n.x / (n.x + n.z) - 0.5 * (1 - blend)) / blend); w.z = 1 - w.x; }
        else w = ((2 - limit) * n + (limit - 1)) / (2 * limit - 1);
    } else w.x = 1;
    float4 r = 0;
    if (w.x > 0) r += w.x * texImage(tex, samp, mode, p.yz);
    if (w.y > 0) r += w.y * texImage(tex, samp, mode, p.xz);
    if (w.z > 0) r += w.z * texImage(tex, samp, mode, p.yx);
    return r;
}
float2 dirToEquirect(float3 d) { return float2(-atan2(d.y, d.x) / TWO_PI + 0.5, asin(clamp(d.z / max(length(d), 1e-20), -1, 1)) / PI + 0.5); }
float2 dirToMirrorBall(float3 d)
{
    d = safeNormalize(d);
    d.y -= 1;
    float k = 2 * safeSqrt(-0.5 * d.y);
    if (k > 0) d /= k;
    return float2(0.5 * (d.x + 1), 0.5 * (d.z + 1));
}
float2 toSphere(float3 p)
{
    float l = length(p);
    if (l <= 0) return 0;
    return float2(p.x == 0 && p.y == 0 ? 0 : 0.5 - atan2(p.x, p.y) / TWO_PI, 1 - acos(clamp(p.z / l, -1, 1)) / PI);
}
float2 toTube(float3 p)
{
    float l = length(p.xy);
    return l > 0 ? float2((1 - atan2(p.x / l, p.y / l) / PI) * 0.5, (p.z + 1) * 0.5) : float2(0);
}

float4 rampLookup(uint base, float f, bool interp)
{
    f = saturate(f) * 255;
    uint i = uint(f);
    float4 a = gRamps[base + i];
    float t = f - i;
    if (interp && t > 0) a = lerp(a, gRamps[base + min(i + 1, 255)], t);
    return a;
}

// Curve nodes: 257 entries between lo and hi, continued in a straight line if asked.
float curveChannel(uint base, uint ch, float x, bool extrapolate)
{
    if (extrapolate && x < 0) { float a = gRamps[base][ch]; return a + (gRamps[base + 1][ch] - a) * x * 256; }
    if (extrapolate && x > 1) { float a = gRamps[base + 256][ch]; return a + (a - gRamps[base + 255][ch]) * (x - 1) * 256; }
    x = saturate(x) * 256;
    uint i = min(uint(x), 255);
    return lerp(gRamps[base + i][ch], gRamps[base + i + 1][ch], x - i);
}
float3 curveLookup(uint base, float3 v, float lo, float hi, bool extrapolate, float f)
{
    float3 x = (v - lo) / (hi - lo);
    return lerp(v, float3(curveChannel(base, 0, x.x, extrapolate), curveChannel(base, 1, x.y, extrapolate), curveChannel(base, 2, x.z, extrapolate)), f);
}

float4 attribute(Ctx c, uint id)
{
    uint i = (id * gP.numTris + c.tri) * 3;
    return gAttr[i] * (1 - c.bary.x - c.bary.y) + gAttr[i + 1] * c.bary.x + gAttr[i + 2] * c.bary.y;
}

float3 flipGreen(float3 c) { return float3(c.x, 1 - c.y, c.z); }
float3 renderTangent(Ctx c)
{
    Tri t = gTris[c.tri];
    return octDecode(t.t0 & ~1u) * (1 - c.bary.x - c.bary.y) + octDecode(t.t1 & ~1u) * c.bary.x + octDecode(t.t2 & ~1u) * c.bary.y;
}
float renderTangentSign(Ctx c)
{
    Tri t = gTris[c.tri];
    return 1 - 2 * ((t.t0 & 1) * (1 - c.bary.x - c.bary.y) + (t.t1 & 1) * c.bary.x + (t.t2 & 1) * c.bary.y);
}
float3 normalMapTangent(Ctx c, float3 T, float sign, float3 color, float strength)
{
    color = 2 * color - 1;
    Tri t = gTris[c.tri];
    float3 N;
    if ((t.mat & PRIM_SMOOTH) != 0) N = octDecode(t.n0) * (1 - c.bary.x - c.bary.y) + octDecode(t.n1) * c.bary.x + octDecode(t.n2) * c.bary.y;
    else N = normalize(cross(t.e1, t.e2));
    color.xy *= strength;
    color.z = lerp(1, color.z, saturate(strength));
    float3 B = sign * cross(N, T);
    float3 r = safeNormalize(color.x * T + color.y * B + color.z * N);
#if HAS_INSTANCES
    if ((t.mat & PRIM_LOCAL) != 0) r = toWorldNormal(c.obj, r);
#endif
    if (c.backfacing) r = -r;
    return any(isnan(r)) || all(r == 0) ? c.N : r;
}
float3 normalMap(Ctx c, float3 color, float strength)
{
    return normalMapTangent(c, renderTangent(c), renderTangentSign(c), color, strength);
}
float3 normalMapOther(Ctx c, float3 color, float strength, uint space)  // 1 object, 2 world, 3/4 Blender variants.
{
    float3 n = 2 * color - 1;
    if (space >= 3) n.yz = -n.yz;
    n = (space == 1 || space == 3) ? toWorldNormal(c.obj, n) : safeNormalize(n);
    if (c.backfacing) n = -n;
    return strength != 1 ? safeNormalize(c.N + (n - c.N) * max(strength, 0)) : n;
}

// Bump: the caller evaluates the height at two offset points.
// Size of a pixel at the shaded point.
float footprint(Ctx c)
{
    if (gP.cameraType == 1) return gP.orthoY * 2 / float(gP.size.y);
    return max(c.rayLength, 1e-3) * (gP.cameraType == 2 ? PI : gP.tanY * 2) / float(gP.size.y);
}
Ctx shifted(Ctx c, float3 d)
{
    Tri t = gTris[c.tri];
    c.P += d;
#if HAS_INSTANCES
    if ((t.mat & PRIM_LOCAL) != 0) {
        Object o = gObjects[c.obj];
        d = float3(dot(o.toObject[0].xyz, d), dot(o.toObject[1].xyz, d), dot(o.toObject[2].xyz, d));
    }
#endif
    float a = dot(t.e1, t.e1), b = dot(t.e1, t.e2), e = dot(t.e2, t.e2), p = dot(d, t.e1), q = dot(d, t.e2);
    float det = a * e - b * b;
    if (det > 0) {
        float2 db = float2(e * p - b * q, a * q - b * p) / det;
        c.bary += db;
        c.uv += db.x * (t.uv1 - t.uv0) + db.y * (t.uv2 - t.uv0);
    }
    return c;
}
float3 bump(float3 N, float3 dx, float3 dy, float h, float hx, float hy, float strength, float dist)
{
    float3 Rx = cross(dy, N), Ry = cross(N, dx);
    float det = dot(dx, Rx);
    float3 g = (hx - h) * Rx + (hy - h) * Ry;
    float3 r = safeNormalize(abs(det) * N - dist * sign(det) * g);
    strength = max(strength, 0);
    return all(r == 0) ? N : normalize(strength * r + (1 - strength) * N);
}

// Color.
float3 rgbToHsv(float3 c)
{
    float mx = maxc(c), mn = minc(c), d = mx - mn, h = 0, s = mx != 0 ? d / mx : 0;
    if (s != 0) {
        float3 k = (mx - c) / d;
        h = c.x == mx ? k.z - k.y : c.y == mx ? 2 + k.x - k.z : 4 + k.y - k.x;
        h /= 6; if (h < 0) h += 1;
    }
    return float3(h, s, mx);
}
float3 hsvToRgb(float3 c)
{
    float h = c.x, s = c.y, v = c.z;
    if (s == 0) return v;
    if (h == 1) h = 0;
    h *= 6;
    float i = floor(h), f = h - i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    return i == 0 ? float3(v, t, p) : i == 1 ? float3(q, v, p) : i == 2 ? float3(p, v, t) : i == 3 ? float3(p, q, v) : i == 4 ? float3(t, p, v) : float3(v, p, q);
}
float3 rgbToHsl(float3 c)
{
    float mx = maxc(c), mn = minc(c), l = min(1, (mx + mn) / 2), h = 0, s = 0;
    if (mx != mn) {
        float d = mx - mn;
        s = l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
        h = mx == c.x ? (c.y - c.z) / d + (c.y < c.z ? 6 : 0) : mx == c.y ? (c.z - c.x) / d + 2 : (c.x - c.y) / d + 4;
    }
    return float3(h / 6, s, l);
}
float3 hslToRgb(float3 c)
{
    float3 n = saturate(float3(abs(c.x * 6 - 3) - 1, 2 - abs(c.x * 6 - 2), 2 - abs(c.x * 6 - 4)));
    return (n - 0.5) * ((1 - abs(2 * c.z - 1)) * c.y) + c.z;
}
float3 hueSat(float3 c, float h, float s, float v, float f)
{
    float3 k = rgbToHsv(c);
    k.x = frac(k.x + h + 0.5); k.y = saturate(k.y * s); k.z *= v;
    return max(lerp(c, hsvToRgb(k), f), 0);
}
float3 brightContrast(float3 c, float b, float k) { return max((1 + k) * c + b - k * 0.5, 0); }
float3 gammaColor(float3 c, float g) { return g == 0 ? float3(1) : select(c > 0, pow(max(c, 1e-30), g), c); }
float3 mixColor(uint type, float t, float3 a, float3 b)
{
    float tm = 1 - t;
    switch (type) {
        case 0: return lerp(a, b, t);
        case 1: return a + t * b;
        case 2: return a * (tm + t * b);
        case 3: return a - t * b;
        case 4: return 1 - (tm + t * (1 - b)) * (1 - a);
        case 5: return select(b != 0, tm * a + t * a / b, a);
        case 6: return lerp(a, abs(a - b), t);
        case 7: return lerp(a, min(a, b), t);
        case 8: return lerp(a, max(a, b), t);
        case 9: return select(a < 0.5, a * (tm + 2 * t * b), 1 - (tm + 2 * t * (1 - b)) * (1 - a));
        case 10: { float3 k = 1 - t * b; return select(a != 0, select(k <= 0, float3(1), min(a / k, 1)), a); }
        case 11: { float3 k = tm + t * b; return select(k <= 0, float3(0), saturate(1 - (1 - a) / k)); }
        case 12: { float3 h2 = rgbToHsv(b); if (h2.y == 0) return a; float3 h = rgbToHsv(a); h.x = h2.x; return lerp(a, hsvToRgb(h), t); }
        case 13: { float3 h = rgbToHsv(a); if (h.y == 0) return a; h.y = tm * h.y + t * rgbToHsv(b).y; return hsvToRgb(h); }
        case 14: { float3 h = rgbToHsv(a); h.z = tm * h.z + t * rgbToHsv(b).z; return hsvToRgb(h); }
        case 15: { float3 h2 = rgbToHsv(b); if (h2.y == 0) return a; float3 h = rgbToHsv(a); h.xy = h2.xy; return lerp(a, hsvToRgb(h), t); }
        case 16: { float3 scr = 1 - (1 - b) * (1 - a); return tm * a + t * ((1 - a) * b * a + a * scr); }
        case 17: return a + t * (2 * b - 1);
        case 18: return max(lerp(a, a + b - 2 * a * b, t), 0);
    }
    return a;
}
float3 blackbodyColor(float t)
{
    if (t >= 12000) return float3(0.8262954810464208, 0.9945080501520986, 1.566307710274283);
    if (t < 800) return float3(5.413294490189271, 0, 0);
    static const float3 r[7] = { float3(1.61919106e+03, -2.05010916e-03, 5.02995757e+00), float3(2.48845471e+03, -1.11330907e-03, 3.22621544e+00), float3(3.34143193e+03, -4.86551192e-04, 1.76486769e+00), float3(4.09461742e+03, -1.27446582e-04, 7.25731635e-01), float3(4.67028036e+03, 2.91258199e-05, 1.26703442e-01), float3(4.59509185e+03, 2.87495649e-05, 1.50345020e-01), float3(3.78717450e+03, 9.35907826e-06, 3.99075871e-01) };
    static const float3 g[7] = { float3(-4.88999748e+02, 6.04330754e-04, -7.55807526e-02), float3(-7.55994277e+02, 3.16730098e-04, 4.78306139e-01), float3(-1.02363977e+03, 1.20223470e-04, 9.36662319e-01), float3(-1.26571316e+03, 4.87340896e-06, 1.27054498e+00), float3(-1.42529332e+03, -4.01150431e-05, 1.43972784e+00), float3(-1.17554822e+03, -2.16378048e-05, 1.30408023e+00), float3(-5.00799571e+02, -4.59832026e-06, 1.09098763e+00) };
    static const float4 b[7] = { float4(5.96945309e-11, -4.85742887e-08, -9.70622247e-05, -4.07936148e-03), float4(2.40430366e-11, 5.55021075e-08, -1.98503712e-04, 2.89312858e-02), float4(-1.40949732e-11, 1.89878968e-07, -3.56632824e-04, 9.10767778e-02), float4(-3.61460868e-11, 2.84822009e-07, -4.93211319e-04, 1.56723440e-01), float4(-1.97075738e-11, 1.75359352e-07, -2.50542825e-04, -2.22783266e-02), float4(-1.61997957e-13, -1.64216008e-08, 3.86216271e-04, -7.38077418e-01), float4(6.72650283e-13, -2.73078809e-08, 4.24098264e-04, -7.52335691e-01) };
    int i = t >= 6365 ? 6 : t >= 3315 ? 5 : t >= 1902 ? 4 : t >= 1449 ? 3 : t >= 1167 ? 2 : t >= 965 ? 1 : 0;
    return max(float3(r[i].x / t + r[i].y * t + r[i].z, g[i].x / t + g[i].y * t + g[i].z, ((b[i].x * t + b[i].y) * t + b[i].z) * t + b[i].w), 0);
}

// Math.
float wrapf(float v, float mx, float mn) { float r = mx - mn; return r != 0 ? v - r * floor((v - mn) / r) : mn; }
float smoothMin(float a, float b, float k)
{
    if (k == 0) return min(a, b);
    float h = max(k - abs(a - b), 0) / k;
    return min(a, b) - h * h * h * k * (1.0 / 6.0);
}
float math(uint op, float a, float b, float c)
{
    switch (op) {
        case 0: return a + b; case 1: return a - b; case 2: return a * b; case 3: return safeDiv(a, b);
        case 4: return sin(a); case 5: return cos(a); case 6: return tan(a);
        case 7: return asin(clamp(a, -1, 1)); case 8: return acos(clamp(a, -1, 1)); case 9: return atan(a);
        case 10: { if (b == 0) return 1; if (a < 0) { if (b != floor(b)) return 0; float r = pow(-a, b); return fmod(abs(b), 2) == 1 ? -r : r; } return a == 0 ? 0 : pow(a, b); }
        case 11: return (a <= 0 || b <= 0) ? 0 : safeDiv(log(a), log(b));
        case 12: return min(a, b); case 13: return max(a, b); case 14: return floor(a + 0.5);
        case 15: return a < b ? 1 : 0; case 16: return a > b ? 1 : 0; case 17: return b != 0 ? fmod(a, b) : 0;
        case 18: return abs(a); case 19: return atan2(a, b); case 20: return floor(a); case 21: return ceil(a);
        case 22: return a - floor(a); case 23: return safeSqrt(a); case 24: return a > 0 ? 1 / sqrt(a) : 0;
        case 25: return sign(a); case 26: return exp(a); case 27: return a * (PI / 180); case 28: return a * (180 / PI);
        case 29: return sinh(a); case 30: return cosh(a); case 31: return tanh(a); case 32: return trunc(a);
        case 33: return floor(safeDiv(a, b)) * b; case 34: return wrapf(a, b, c);
        case 35: return abs(a - b) <= max(c, 1.1920929e-7) ? 1 : 0; case 36: return a * b + c;
        case 37: return b != 0 ? abs(frac((a - b) / (b * 2)) * b * 2 - b) : 0;
        case 38: return smoothMin(a, b, c); case 39: return -smoothMin(-a, -b, c);
        case 40: return b != 0 ? a - floor(a / b) * b : 0;
    }
    return 0;
}
void vectorMath(uint op, float3 a, float3 b, float3 c, float s, out float3 v, out float f)
{
    v = 0; f = 0;
    switch (op) {
        case 0: v = a + b; break; case 1: v = a - b; break; case 2: v = a * b; break; case 3: v = safeDiv(a, b); break;
        case 4: v = cross(a, b); break; case 5: { float l = dot(b, b); v = l != 0 ? dot(a, b) / l * b : float3(0); break; }
        case 6: { float3 n = safeNormalize(b); v = a - 2 * n * dot(a, n); break; }
        case 7: f = dot(a, b); break; case 8: f = distance(a, b); break; case 9: f = length(a); break;
        case 10: v = a * s; break; case 11: v = safeNormalize(a); break; case 12: v = floor(safeDiv(a, b)) * b; break;
        case 13: v = floor(a); break; case 14: v = ceil(a); break;
        case 15: v = float3(math(17, a.x, b.x, 0), math(17, a.y, b.y, 0), math(17, a.z, b.z, 0)); break;
        case 16: v = a - floor(a); break; case 17: v = abs(a); break; case 18: v = min(a, b); break; case 19: v = max(a, b); break;
        case 20: v = float3(wrapf(a.x, b.x, c.x), wrapf(a.y, b.y, c.y), wrapf(a.z, b.z, c.z)); break;
        case 21: v = sin(a); break; case 22: v = cos(a); break; case 23: v = tan(a); break;
        case 24: v = refract(a, normalize(b), s); break; case 25: v = dot(c, b) < 0 ? a : -a; break;
        case 26: v = a * b + c; break; case 27: v = float3(math(10, a.x, b.x, 0), math(10, a.y, b.y, 0), math(10, a.z, b.z, 0)); break;
        case 28: v = sign(a); break; case 29: v = floor(a + 0.5); break;
    }
}
float mapRange(float v, float a, float b, float c, float d, float steps, uint type, bool cl)
{
    float r = 0;
    if (a != b) {
        float f = (v - a) / (b - a);
        if (type == 1) f = steps > 0 ? floor(f * (steps + 1)) / steps : 0;
        else if (type == 2) { f = a > b ? 1 - smoothstep(b, a, v) : smoothstep(a, b, v); }
        else if (type == 3) { f = saturate(f); f = f * f * f * (f * (f * 6 - 15) + 10); }
        r = c + f * (d - c);
        if (cl && type < 2) r = c > d ? clamp(r, d, c) : clamp(r, c, d);
    }
    return r;
}
float3x3 eulerMatrix(float3 r)
{
    float3 s = sin(r), c = cos(r);
    return float3x3(c.y * c.z, s.x * s.y * c.z - c.x * s.z, c.x * s.y * c.z + s.x * s.z,
                    c.y * s.z, s.x * s.y * s.z + c.x * c.z, c.x * s.y * s.z - s.x * c.z,
                    -s.y, s.x * c.y, c.x * c.y);
}
float3 mapping(uint type, float3 v, float3 loc, float3 rot, float3 scale)
{
    float3x3 R = eulerMatrix(rot);
    if (type == 0) return mul(R, v * scale) + loc;
    if (type == 1) return safeDiv(mul(transpose(R), v - loc), scale);
    if (type == 2) return mul(R, v * scale);
    return safeNormalize(mul(R, safeDiv(v, scale)));
}

float fresnelNode(Ctx c, float ior, float3 N)
{
    float ct, eta = max(ior, 1e-5);
    return fresnelDielectric(abs(dot(c.I, N)), c.backfacing ? 1 / eta : eta, ct);
}
float layerFacing(Ctx c, float blend, float3 N)
{
    float f = abs(dot(c.I, N));
    if (blend != 0.5) { blend = clamp(blend, 0, 1 - 1e-5); f = pow(f, blend < 0.5 ? 2 * blend : 0.5 / (1 - blend)); }
    return 1 - f;
}
float layerFresnel(Ctx c, float blend, float3 N)
{
    float ct, eta = max(1 - blend, 1e-5);
    return fresnelDielectric(abs(dot(c.I, N)), c.backfacing ? eta : 1 / eta, ct);
}

// Noise.
uint jenkins(uint4 k, uint n)
{
    uint a = 0xdeadbeefu + (n << 2) + 13, b = a, c = a;
#define ROT(x, r) (((x) << (r)) | ((x) >> (32 - (r))))
    if (n == 4) {
        a += k.x; b += k.y; c += k.z;
        a -= c; a ^= ROT(c, 4); c += b; b -= a; b ^= ROT(a, 6); a += c; c -= b; c ^= ROT(b, 8); b += a;
        a -= c; a ^= ROT(c, 16); c += b; b -= a; b ^= ROT(a, 19); a += c; c -= b; c ^= ROT(b, 4); b += a;
        a += k.w;
    } else { a += k.x; if (n > 1) b += k.y; if (n > 2) c += k.z; }
    c ^= b; c -= ROT(b, 14); a ^= c; a -= ROT(c, 11); b ^= a; b -= ROT(a, 25); c ^= b; c -= ROT(b, 16);
    a ^= c; a -= ROT(c, 4); b ^= a; b -= ROT(a, 14); c ^= b; c -= ROT(b, 24);
    return c;
}
float hashF(float4 k, uint n) { return float(jenkins(asuint(k), n)) * (1.0 / 4294967295.0); }
float grad(uint h, float4 p, uint n)
{
    float u, v, s = 0;
    if (n == 1) { h &= 15; float g = 1 + (h & 7); return ((h & 8) != 0 ? -g : g) * p.x; }
    if (n == 2) { h &= 7; u = h < 4 ? p.x : p.y; v = 2 * (h < 4 ? p.y : p.x); }
    else if (n == 3) { h &= 15; u = h < 8 ? p.x : p.y; float vt = (h == 12 || h == 14) ? p.x : p.z; v = h < 4 ? p.y : vt; }
    else { h &= 31; u = h < 24 ? p.x : p.y; v = h < 16 ? p.y : p.z; s = h < 8 ? p.z : p.w; s = (h & 4) != 0 ? -s : s; }
    return ((h & 1) != 0 ? -u : u) + ((h & 2) != 0 ? -v : v) + s;
}
float perlin(float4 p, uint n)
{
    p = fmod(p, 100000.0);
    float4 fl = floor(p), f = p - fl, w = f * f * f * (f * (f * 6 - 15) + 10);
    int4 i = int4(fl);
    float r = 0;
    for (uint k = 0; k < (1u << n); k++) {
        uint4 o = uint4(k & 1, (k >> 1) & 1, (k >> 2) & 1, (k >> 3) & 1);
        float4 ww = select(o != 0, w, 1 - w);
        float q = ww.x * (n > 1 ? ww.y : 1) * (n > 2 ? ww.z : 1) * (n > 3 ? ww.w : 1);
        r += q * grad(jenkins(uint4(i) + o, n), f - float4(o), n);
    }
    return r * (n == 1 ? 0.25 : n == 2 ? 0.6616 : n == 3 ? 0.9820 : 0.8344);
}
float fbm(float4 p, uint n, float detail, float rough, float lac, bool normalize)
{
    float fs = 1, amp = 1, mx = 0, sum = 0;
    int k = int(detail);
    for (int i = 0; i <= k; i++) { sum += perlin(fs * p, n) * amp; mx += amp; amp *= rough; fs *= lac; }
    float rmd = detail - floor(detail);
    if (rmd != 0) {
        float s2 = sum + perlin(fs * p, n) * amp;
        return normalize ? lerp(0.5 * sum / mx + 0.5, 0.5 * s2 / (mx + amp) + 0.5, rmd) : lerp(sum, s2, rmd);
    }
    return normalize ? 0.5 * sum / mx + 0.5 : sum;
}
float4 noiseOffset(float seed, uint n)
{
    if (n == 1) return float4(100 + hashF(float4(seed, 0, 0, 0), 1) * 100, 0, 0, 0);
    float4 r = 0;
    for (uint i = 0; i < n; i++) r[i] = 100 + hashF(float4(seed, float(i), 0, 0), 2) * 100;
    return r;
}
void noiseTexture(float3 v, float w, uint n, float scale, float detail, float rough, float lac, float dist, bool norm, bool wantColor, out float f, out float3 col)
{
    float4 p = n == 1 ? float4(w, 0, 0, 0) : n == 2 ? float4(v.xy, 0, 0) : n == 3 ? float4(v, 0) : float4(v, w);
    p *= scale;
    detail = clamp(detail, 0, 15); rough = max(rough, 0);
    if (dist != 0) { float4 q = 0; for (uint i = 0; i < n; i++) q[i] = perlin(p + noiseOffset(float(i), n), n) * dist; p += q; }
    f = fbm(p, n, detail, rough, lac, norm);
    col = f;
    if (wantColor) {
        col.y = fbm(p + noiseOffset(float(n), n), n, detail, rough, lac, norm);
        col.z = fbm(p + noiseOffset(float(n + 1), n), n, detail, rough, lac, norm);
    }
}
float checker(float3 p)
{
    int3 i = abs(int3(floor((p + 0.000001) * 0.999999)));
    return ((i.x % 2 == i.y % 2) == (i.z % 2 != 0)) ? 1 : 0;
}
float gradientTex(float3 p, uint type)
{
    float r = 0;
    if (type == 0) r = p.x;
    else if (type == 1) r = sqr(max(p.x, 0));
    else if (type == 2) { float t = saturate(p.x); r = t * t * (3 - 2 * t); }
    else if (type == 3) r = (p.x + p.y) * 0.5;
    else if (type == 4) r = atan2(p.y, p.x) / TWO_PI + 0.5;
    else { r = max(0.999999 - length(p), 0); if (type == 5) r *= r; }
    return saturate(r);
}
float waveTex(uint type, uint bands, uint rings, uint profile, float3 p, float dist, float detail, float dscale, float drough, float phase)
{
    p = (p + 0.000001) * 0.999999;
    float n;
    if (type == 0) n = bands == 0 ? p.x * 20 : bands == 1 ? p.y * 20 : bands == 2 ? p.z * 20 : (p.x + p.y + p.z) * 10;
    else n = length(p * (rings == 0 ? float3(0, 1, 1) : rings == 1 ? float3(1, 0, 1) : rings == 2 ? float3(1, 1, 0) : float3(1))) * 20;
    n += phase;
    if (dist != 0) n += dist * (fbm(float4(p * dscale, 0), 3, clamp(detail, 0, 15), drough, 2, true) * 2 - 1);
    if (profile == 0) return 0.5 + 0.5 * sin(n - PI / 2);
    n /= TWO_PI;
    return profile == 1 ? n - floor(n) : abs(n - floor(n + 0.5)) * 2;
}
float2 brickTex(float3 p, float mortar, float smooth, float bias, float width, float height, float offs, int offFreq, float squash, int squashFreq)
{
    int row = int(floor(p.y / height));
    float off = 0;
    if (offFreq != 0 && squashFreq != 0) { width *= (row % squashFreq) != 0 ? 1 : squash; off = (row % offFreq) != 0 ? 0 : width * offs; }
    int num = int(floor((p.x + off) / width));
    float x = p.x + off - width * num, y = p.y - height * row;
    uint n = uint((row << 16) + (num & 0xffff));
    n = (n + 1013u) & 0x7fffffffu;
    n = (n >> 13) ^ n;
    n = (n * (n * n * 60493u + 19990303u) + 1376312589u) & 0x7fffffffu;
    float tint = saturate(0.5 * (float(n) / 1073741824.0) + bias);
    float d = min(min(x, y), min(width - x, height - y));
    if (d >= mortar) return float2(tint, 0);
    if (smooth == 0) return float2(tint, 1);
    float t = saturate((1 - d / mortar) / smooth);
    return float2(tint, t * t * (3 - 2 * t));
}
float3 magicTex(float3 p, float scale, int n, float d)
{
    p = fmod(p * scale, TWO_PI);
    float x = sin((p.x + p.y + p.z) * 5), y = cos((-p.x + p.y - p.z) * 5), z = -cos((-p.x - p.y + p.z) * 5);
    if (n > 0) { x *= d; y *= d; z *= d; y = -cos(x - y + z) * d; }
    if (n > 1) x = cos(x - y - z) * d;
    if (n > 2) z = sin(-x - y - z) * d;
    if (n > 3) x = -cos(-x + y - z) * d;
    if (n > 4) y = -sin(-x + y + z) * d;
    if (n > 5) y = -cos(-x + y + z) * d;
    if (n > 6) x = cos(x + y + z) * d;
    if (n > 7) z = sin(x + y - z) * d;
    if (n > 8) x = -cos(-x - y + z) * d;
    if (n > 9) y = -sin(x - y + z) * d;
    if (d != 0) { x /= 2 * d; y /= 2 * d; z /= 2 * d; }
    return float3(0.5 - x, 0.5 - y, 0.5 - z);
}

float3 objectCoord(Ctx c)
{
    Object o = gObjects[c.obj];
    float4 p = float4(c.P, 1);
    return float3(dot(o.toObject[0], p), dot(o.toObject[1], p), dot(o.toObject[2], p));
}
float3 cameraCoord(Ctx c)
{
    float3 v = c.P - gP.camToWorld[3].xyz;
    return float3(dot(v, gP.camToWorld[0].xyz), dot(v, gP.camToWorld[1].xyz), -dot(v, gP.camToWorld[2].xyz));
}
float3 windowCoord(Ctx c)
{
    float3 v = cameraCoord(c);
    return float3((v.xy / max(v.z, 1e-6) - float2(gP.shiftX, gP.shiftY)) / float2(gP.tanX, gP.tanY) * 0.5 + 0.5, 0);
}
float3 radialTangent(Ctx c)     // Default tangent: around the object's Z axis.
{
    if (c.vol != NONE) return float3(1, 0, 0);
    float3 g = objectCoord(c);
    float3 t = toWorldDir(c.obj, float3(-g.y, g.x, 0));
    return safeNormalize(cross(c.N, safeNormalize(cross(t, c.N))), float3(1, 0, 0));
}
