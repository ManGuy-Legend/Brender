// More of Blender's nodes: noise variants, Voronoi, Gabor, sky, vector tools and nodes that trace rays.
// Follows the versions in Cycles (Apache-2.0).

// Fractal noise besides fBM. type: 0 multifractal, 2 hybrid, 3 ridged, 4 hetero terrain.
float noiseFractal(uint type, float4 p, uint n, float detail, float rough, float lac, float offset, float gain)
{
    float pwr = 1, value = 1;
    int k = int(detail);
    float rmd = detail - floor(detail);
    if (type == 0) {
        for (int i = 0; i <= k; i++) { value *= pwr * perlin(p, n) + 1; pwr *= rough; p *= lac; }
        if (rmd != 0) value *= rmd * pwr * perlin(p, n) + 1;
        return value;
    }
    if (type == 2) {
        float weight = 1;
        value = 0;
        for (int i = 0; weight > 0.001 && i <= k; i++) {
            weight = min(weight, 1);
            float s = (perlin(p, n) + offset) * pwr;
            pwr *= rough;
            value += weight * s;
            weight *= gain * s;
            p *= lac;
        }
        if (rmd != 0 && weight > 0.001) value += rmd * min(weight, 1) * (perlin(p, n) + offset) * pwr;
        return value;
    }
    pwr = rough;
    if (type == 3) {
        float s = sqr(offset - abs(perlin(p, n)));
        value = s;
        for (int i = 1; i <= k; i++) {
            p *= lac;
            float weight = saturate(s * gain);
            s = sqr(offset - abs(perlin(p, n))) * weight;
            value += s * pwr;
            pwr *= rough;
        }
        return value;
    }
    value = offset + perlin(p, n);
    p *= lac;
    for (int i = 1; i <= k; i++) { value += (perlin(p, n) + offset) * pwr * value; pwr *= rough; p *= lac; }
    if (rmd != 0) value += rmd * (perlin(p, n) + offset) * pwr * value;
    return value;
}
void noiseTextureOther(uint type, float3 v, float w, uint n, float scale, float detail, float rough, float lac, float offset, float gain, float dist, out float f, out float3 col)
{
    float4 p = n == 1 ? float4(w, 0, 0, 0) : n == 2 ? float4(v.xy, 0, 0) : n == 3 ? float4(v, 0) : float4(v, w);
    p *= scale;
    detail = clamp(detail, 0, 15); rough = max(rough, 0);
    if (dist != 0) { float4 q = 0; for (uint i = 0; i < n; i++) q[i] = perlin(p + noiseOffset(float(i), n), n) * dist; p += q; }
    f = noiseFractal(type, p, n, detail, rough, lac, offset, gain);
    col = float3(f, noiseFractal(type, p + noiseOffset(float(n), n), n, detail, rough, lac, offset, gain), noiseFractal(type, p + noiseOffset(float(n + 1), n), n, detail, rough, lac, offset, gain));
}

// Voronoi. Points of a cell and its color; `n` is the number of dimensions.
int4 pcg(int4 v, uint n)
{
    v = v * 1664525 + 1013904223;
    if (n == 2) {
        v.x += v.y * 1664525; v.y += v.x * 1664525;
        v ^= v >> 16;
        v.x += v.y * 1664525; v.y += v.x * 1664525;
    } else if (n == 3) {
        v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
        v ^= v >> 16;
        v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    } else {
        v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
        v ^= v >> 16;
        v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
    }
    return v & 0x7fffffff;
}
float4 cellPoint(int4 c, uint n)
{
    if (n == 1) return float4(hashF(float4(float(c.x), 0, 0, 0), 1), 0, 0, 0);
    float4 r = float4(pcg(c, n)) * (1.0 / 2147483647.0);
    return n == 2 ? float4(r.xy, 0, 0) : n == 3 ? float4(r.xyz, 0) : r;
}
float3 cellColor(int4 c, uint n)
{
    if (n == 1) { float k = float(c.x); return float3(hashF(float4(k, 0, 0, 0), 1), hashF(float4(k, 1, 0, 0), 2), hashF(float4(k, 2, 0, 0), 2)); }
    if (n == 2) c.z = 0;
    return float4(pcg(c, max(n, 3u))).xyz * (1.0 / 2147483647.0);
}
float vorDistance(float4 a, float4 b, uint metric, float e, uint n)
{
    float4 d = abs(a - b);
    if (n == 1) return d.x;
    if (metric == 0) return length(d);
    if (metric == 1) return d.x + d.y + d.z + d.w;
    if (metric == 2) return max(max(d.x, d.y), max(d.z, d.w));
    float4 q = select(d > 0, pow(max(d, 1e-30), e), float4(0));
    return pow(q.x + q.y + q.z + q.w, 1 / e);
}
int4 cellOffset(uint i, uint r, uint n)
{
    uint s = 2 * r + 1;
    int4 o = int4(int(i % s), int(i / s % s), int(i / (s * s) % s), int(i / (s * s * s))) - int(r);
    return int4(o.x, n > 1 ? o.y : 0, n > 2 ? o.z : 0, n > 3 ? o.w : 0);
}
struct VorOut { float distance; float3 color; float4 position; }

VorOut vorCell(uint feature, float4 p, uint n, uint metric, float e, float random, float smooth)
{
    float4 cf = floor(p), l = p - cf;
    int4 cell = int4(cf);
    VorOut r = {};
    if (feature == 2 && smooth != 0) {
        const uint count = n == 1 ? 5 : n == 2 ? 25 : n == 3 ? 125 : 625;
        float h = -1;
        for (uint i = 0; i < count; i++) {
            int4 o = cellOffset(i, 2, n);
            float4 q = float4(o) + cellPoint(cell + o, n) * random;
            float d = vorDistance(q, l, metric, e, n);
            h = h == -1 ? 1 : smoothstep(0, 1, 0.5 + 0.5 * (r.distance - d) / smooth);
            float k = smooth * h * (1 - h);
            r.distance = lerp(r.distance, d, h) - k;
            k /= 1 + 3 * smooth;
            r.color = lerp(r.color, cellColor(cell + o, n), h) - k;
            r.position = lerp(r.position, q, h) - k;
        }
        r.position += cf;
        return r;
    }
    const uint count = n == 1 ? 3 : n == 2 ? 9 : n == 3 ? 27 : 81;
    float d1 = 1e30, d2 = 1e30;
    int4 o1 = 0, o2 = 0;
    float4 p1 = 0, p2 = 0;
    for (uint i = 0; i < count; i++) {
        int4 o = cellOffset(i, 1, n);
        float4 q = float4(o) + cellPoint(cell + o, n) * random;
        float d = vorDistance(q, l, metric, e, n);
        if (d < d1) { d2 = d1; o2 = o1; p2 = p1; d1 = d; o1 = o; p1 = q; }
        else if (d < d2) { d2 = d; o2 = o; p2 = q; }
    }
    bool second = feature == 1;
    r.distance = second ? d2 : d1;
    r.color = cellColor(cell + (second ? o2 : o1), n);
    r.position = (second ? p2 : p1) + cf;
    if (n < 4) r.position.w = 0;
    return r;
}
float vorEdge(float4 p, uint n, float random)
{
    float4 cf = floor(p), l = p - cf;
    int4 cell = int4(cf);
    if (n == 1) {
        float m = cellPoint(cell, 1).x * random, a = -1 + cellPoint(cell - int4(1, 0, 0, 0), 1).x * random, b = 1 + cellPoint(cell + int4(1, 0, 0, 0), 1).x * random;
        return min(abs((m + a) / 2 - l.x), abs((m + b) / 2 - l.x));
    }
    const uint count = n == 2 ? 9 : n == 3 ? 27 : 81;
    float4 c = 0;
    float d1 = 1e30;
    for (uint i = 0; i < count; i++) {
        int4 o = cellOffset(i, 1, n);
        float4 q = float4(o) + cellPoint(cell + o, n) * random - l;
        float d = dot(q, q);
        if (d < d1) { d1 = d; c = q; }
    }
    d1 = 1e30;
    for (uint i = 0; i < count; i++) {
        int4 o = cellOffset(i, 1, n);
        float4 q = float4(o) + cellPoint(cell + o, n) * random - l, e = q - c;
        if (dot(e, e) > 0.0001) d1 = min(d1, dot((c + q) / 2, normalize(e)));
    }
    return d1;
}
float vorRadius(float4 p, uint n, float random)
{
    float4 cf = floor(p), l = p - cf;
    int4 cell = int4(cf), co = 0;
    const uint count = n == 1 ? 3 : n == 2 ? 9 : n == 3 ? 27 : 81;
    float4 c = 0, c2 = 0;
    float d1 = 1e30;
    for (uint i = 0; i < count; i++) {
        int4 o = cellOffset(i, 1, n);
        float4 q = float4(o) + cellPoint(cell + o, n) * random;
        float d = distance(q, l);
        if (d < d1) { d1 = d; c = q; co = o; }
    }
    d1 = 1e30;
    for (uint i = 0; i < count; i++) {
        int4 o = cellOffset(i, 1, n);
        if (all(o == 0)) continue;
        o += co;
        float4 q = float4(o) + cellPoint(cell + o, n) * random;
        float d = distance(q, c);
        if (d < d1) { d1 = d; c2 = q; }
    }
    return distance(c, c2) / 2;
}
VorOut voronoi(uint feature, uint n, uint metric, bool normalize, float3 v, float w, float scale, float detail, float rough, float lac, float smooth, float e, float random)
{
    float4 p = (n == 1 ? float4(w, 0, 0, 0) : n == 2 ? float4(v.xy, 0, 0) : n == 3 ? float4(v, 0) : float4(v, w)) * scale;
    detail = clamp(detail, 0, 15); rough = saturate(rough); random = saturate(random); smooth = clamp(smooth / 2, 0, 0.5);
    VorOut r = {};
    if (feature == 4) { r.distance = vorRadius(p, n, random); return r; }
    float amp = 1, s = 1, rmd = detail - floor(detail), far = 0.5 + 0.5 * random;
    bool zero = detail == 0 || rough == 0;
    int last = zero ? 0 : int(ceil(detail));
    if (feature == 3) {
        float mx = far;
        r.distance = 8;
        for (int i = 0; i <= last; i++) {
            float d = vorEdge(p * s, n, random);
            if (zero) { r.distance = d; break; }
            float m2 = lerp(mx, far / s, amp), d2 = lerp(r.distance, min(r.distance, d / s), amp);
            if (float(i) <= detail) { mx = m2; r.distance = d2; s *= lac; amp *= rough; }
            else if (rmd != 0) { mx = lerp(mx, m2, rmd); r.distance = lerp(r.distance, min(r.distance, d2), rmd); }
        }
        if (normalize) r.distance /= mx;
        return r;
    }
    far = vorDistance(0, float4(far, n > 1 ? far : 0, n > 2 ? far : 0, n > 3 ? far : 0), metric, e, n) * (feature == 1 ? 2 : 1);
    float mx = 0;
    for (int i = 0; i <= last; i++) {
        VorOut o = vorCell(feature, p * s, n, metric, e, random, smooth);
        if (zero) { mx = 1; r = o; break; }
        float4 q = lerp(r.position, o.position / s, amp);
        if (float(i) <= detail) {
            mx += amp; r.distance += o.distance * amp; r.color += o.color * amp; r.position = q;
            s *= lac; amp *= rough;
        } else if (rmd != 0) {
            mx += amp * rmd; r.distance += o.distance * amp * rmd; r.color += o.color * amp * rmd; r.position = lerp(r.position, q, rmd);
        }
    }
    if (normalize) { r.distance /= mx * far; r.color /= mx; }
    r.position = scale != 0 ? r.position / scale : float4(0);
    return r;
}
float3 vorPosition(VorOut v, uint n) { return n == 1 ? float3(0) : v.position.xyz; }
float vorW(VorOut v, uint n) { return n == 1 ? v.position.x : n == 4 ? v.position.w : 0; }

// Gabor noise: value, phase and intensity.
float3 gaborTex(uint type, float3 v, float scale, float freq, float aniso, float angle, float3 dir)
{
    bool flat = type == 0;
    v *= scale;
    if (flat) v.z = 0;
    float iso = 1 - saturate(aniso);
    freq = max(freq, 0.001);
    float3 base = flat ? float3(cos(angle), sin(angle), 0) : normalize(dir), cell = floor(v), l = v - cell;
    float2 sum = 0;
    for (int c = 0; c < (flat ? 9 : 27); c++) {
        float3 off = float3(float(c % 3 - 1), float(c / 3 % 3 - 1), flat ? 0 : float(c / 9 - 1)), k = cell + off, p = l - off;
        for (int i = 0; i < 8; i++) {
            float4 a, b, w;
            float3 center, o = base;
            float weight;
            if (flat) {
                b = float4(k.xy, i * 3 + 1, 0);
                center = float3(hashF(b, 3), hashF(b.zxyw, 3), 0);
            } else {
                b = float4(k, i * 3 + 1);
                center = float3(hashF(b, 4), hashF(b.zxwy, 4), hashF(b.wzyx, 4));
            }
            float3 q = p - center;
            float d2 = dot(q, q);
            if (d2 >= 1) continue;
            if (flat) {
                float t = angle + (hashF(float4(k.xy, i * 3, 0), 3) - 0.5) * PI * iso;
                o = float3(cos(t), sin(t), 0);
                weight = hashF(float4(k.xy, i * 3 + 2, 0), 3);
            } else {
                a = float4(k, i * 3);
                if (iso != 0) {
                    float inc = acos(clamp(base.z, -1, 1)) + hashF(a, 4) * PI * iso;
                    float lxy = length(base.xy), az = (base.y < 0 ? -1.0 : 1.0) * (lxy > 0 ? acos(clamp(base.x / lxy, -1, 1)) : 0) + hashF(a.zxwy, 4) * PI * iso;
                    o = float3(sin(inc) * cos(az), sin(inc) * sin(az), cos(inc));
                }
                weight = hashF(float4(k, i * 3 + 2), 4);
            }
            float env = exp(-PI * d2) * (0.5 + 0.5 * cos(PI * d2)), t = TWO_PI * dot(q, freq * o);
            sum += (weight < 0.5 ? -env : env) * float2(cos(t), sin(t));
        }
    }
    float norm = 6 * sqrt(8 * 0.5 * (flat ? 0.25 : 1 / (4 * 1.41421356)));
    return float3(sum.y / norm * 0.5 + 0.5, (atan2(sum.y, sum.x) + PI) / TWO_PI, length(sum) / norm);
}

// Sky. The constants start at `t` in gRamps.
float3 xyzToRgb(float3 c) { return float3(dot(c, float3(3.2404542, -1.5371385, -0.4985314)), dot(c, float3(-0.9692660, 1.8760108, 0.0415560)), dot(c, float3(0.0556434, -0.2040259, 1.0572252))); }
float3 skyTex(uint type, uint t, uint tex, float3 d)
{
    d = safeNormalize(d);
    float theta = acos(clamp(d.z, -1, 1));
    float4 a = gRamps[t];
    if (type >= 2) {
        float4 b = gRamps[t + 1], c = gRamps[t + 2];     // a: bottom, sun elevation. b: top, rotation. c: size, intensity, horizon.
        float phi = atan2(d.y, d.x), elev = PI / 2 - theta;
        float3 xyz = 0, sun = float3(cos(a.w) * sin(b.w), cos(a.w) * cos(b.w), sin(a.w));
        sun = float3(sin(a.w - PI / 2) * cos(b.w - PI / 2), sin(a.w - PI / 2) * sin(b.w - PI / 2), cos(a.w - PI / 2));
        float ang = 2 * atan2(length(d - sun), length(d + sun)), h = c.x * 0.5;
        if (c.x >= 0 && ang < h && elev > c.z) xyz = lerp(a.xyz, b.xyz, (elev - a.w) / c.x + 0.5) * c.y * (1 - 0.6 * (1 - sqrt(max(1 - sqr(ang / h), 0))));
        float2 uv = float2(frac((-phi - PI / 2 + b.w) / TWO_PI), (elev < 0 ? -1.0 : 1.0) * sqrt(abs(elev) * 2 / PI) * 0.5 + 0.5);
        xyz += tex2D(tex).SampleLevel(gSamplers[5], uv, 0).xyz;
        return max(xyzToRgb(xyz), 0);
    }
    float phi = -atan2(d.y, d.x) + PI / 2, st = a.x, sp = a.y;
    float gamma = acos(clamp(sin(theta) * sin(st) * cos(sp - phi) + cos(theta) * cos(st), -1, 1));
    theta = min(theta, PI / 2 - 0.001);
    float ct = cos(theta), cg = cos(gamma);
    float3 rad = gRamps[t + 1].xyz, r, k[9];
    for (uint i = 0; i < 9; i++) k[i] = gRamps[t + 2 + i].xyz;
    if (type == 0) {
        r = rad * (1 + k[0] * exp(k[1] / ct)) * (1 + k[2] * exp(k[3] * gamma) + k[4] * cg * cg);
        // From xyY, with Y first.
        float Y = r.x, x = r.y, y = r.z;
        float3 xyz = y != 0 ? float3(x / y * Y, Y, Y != 0 ? (1 - x - y) / y * Y : 0) : float3(0);
        return max(xyzToRgb(xyz), 0);
    }
    float ray = cg * cg;
    r = rad * (1 + k[0] * exp(k[1] / (ct + 0.01))) * (k[2] + k[3] * exp(k[4] * gamma) + k[5] * ray + k[6] * (1 + ray) / pow(1 + k[8] * k[8] - 2 * k[8] * cg, 1.5) + k[7] * sqrt(max(ct, 0)));
    return max(xyzToRgb(r), 0) * (TWO_PI / 683);
}
float3 wavelengthColor(uint t, float nm)
{
    float x = (nm - 380) / 5;
    int i = int(x);
    if (i < 0 || i >= 80) return 0;
    return max(xyzToRgb(lerp(gRamps[t + i].xyz, gRamps[t + i + 1].xyz, x - i)) / 2.52, 0);
}

// Vectors.
float3 vectorRotate(uint type, bool inv, float3 v, float3 center, float3 axis, float angle, float3 euler)
{
    if (type == 4) { float3x3 R = eulerMatrix(euler); return mul(inv ? transpose(R) : R, v - center) + center; }
    axis = type == 1 ? float3(1, 0, 0) : type == 2 ? float3(0, 1, 0) : type == 3 ? float3(0, 0, 1) : axis;
    float l = length(axis);
    return l != 0 ? rotateAround(v - center, axis / l, inv ? -angle : angle) + center : v;
}
float3 toObjectDir(uint obj, float3 v) { Object o = gObjects[obj]; return float3(dot(o.toObject[0].xyz, v), dot(o.toObject[1].xyz, v), dot(o.toObject[2].xyz, v)); }
float3 toObjectPoint(uint obj, float3 p) { Object o = gObjects[obj]; return float3(dot(o.toObject[0], float4(p, 1)), dot(o.toObject[1], float4(p, 1)), dot(o.toObject[2], float4(p, 1))); }
float3 toObjectNormal(uint obj, float3 n)
{
    Object o = gObjects[obj];
    return safeNormalize(o.toWorld[0].xyz * n.x + o.toWorld[1].xyz * n.y + o.toWorld[2].xyz * n.z);
}
// Spaces: 0 world, 1 object, 2 camera. Types: 0 vector, 1 point, 2 normal.
float3 vectorTransform(Ctx c, float3 v, uint type, uint from, uint to, bool hasObject)
{
    float4x4 m = gP.camToWorld;
    float3 X = m[0].xyz, Y = m[1].xyz, Z = -m[2].xyz, P = m[3].xyz;
    if (from != to) {
        if (from == 1 && hasObject) v = type == 0 ? toWorldDir(c.obj, v) : type == 1 ? toWorldPoint(c.obj, v) : toWorldNormal(c.obj, v);
        else if (from == 2) v = X * v.x + Y * v.y + Z * v.z + (type == 1 ? P : float3(0));
        if (to == 1 && hasObject) v = type == 0 ? toObjectDir(c.obj, v) : type == 1 ? toObjectPoint(c.obj, v) : toObjectNormal(c.obj, v);
        else if (to == 2) { if (type == 1) v -= P; v = float3(dot(v, X), dot(v, Y), dot(v, Z)); }
    }
    return type == 2 ? safeNormalize(v) : v;
}
float3 transformPoint(uint t, float3 p) { return float3(dot(gRamps[t], float4(p, 1)), dot(gRamps[t + 1], float4(p, 1)), dot(gRamps[t + 2], float4(p, 1))); }
float3 axisTangent(Ctx c, float3 g, uint axis)
{
    g -= 0.5;
    float3 t = axis == 0 ? float3(0, -g.z, g.y) : axis == 1 ? float3(-g.z, 0, g.x) : float3(-g.y, g.x, 0);
    return safeNormalize(cross(c.N, safeNormalize(cross(toWorldNormal(c.obj, t), c.N))), float3(1, 0, 0));
}
float3 uvTangent(Ctx c, float3 t) { return safeNormalize(cross(c.N, safeNormalize(cross(toWorldNormal(c.obj, t), c.N))), float3(1, 0, 0)); }
float4 quaternionMix(float4 a, float4 b, float t)
{
    float d = dot(a, b);
    if (d < 0) { b = -b; d = -d; }
    if (d > 0.9995) return normalize(lerp(a, b, t));
    float w = acos(d);
    return (sin((1 - t) * w) * a + sin(t * w) * b) / sin(w);
}

float wireframe(Ctx c, float size, bool pixels)
{
    if (c.radius > 0) return 0;
    Tri t = gTris[c.tri];
    float3 p[3] = { t.p0, t.p0 + t.e1, t.p0 + t.e2 };
#if HAS_INSTANCES
    if ((t.mat & PRIM_LOCAL) != 0) for (uint i = 0; i < 3; i++) p[i] = toWorldPoint(c.obj, p[i]);
#endif
    float w = 0.5 * size * (pixels ? footprint(c) : 1);
    for (uint i = 0; i < 3; i++) {
        float3 e = p[i] - p[(i + 2) % 3], k = cross(e, c.P - p[i]);
        if (dot(k, k) < dot(e, e) * w * w) return 1;
    }
    return 0;
}
float lightFalloff(Ctx c, float strength, float smooth, uint power)
{
    if (c.rayLength >= 1e10) return strength;
    float t = c.rayLength;
    if (power > 0) strength *= t;
    if (power > 1) strength *= t;
    return smooth > 0 ? strength * t * t / (smooth + t * t) : strength;
}
// Table of an IES light: sizes, then angles, then intensities.
float iesTex(uint t, float3 v, float strength)
{
    v = safeNormalize(v);
    float ver = acos(clamp(-v.z, -1, 1)), hor = atan2(v.x, v.y) + PI;
    int nh = int(gRamps[t].x), nv = int(gRamps[t].y);
    uint H = t + 1, V = H + uint(nh), I = V + uint(nv);
    if (hor < gRamps[H].x || hor >= gRamps[V - 1].x || ver < gRamps[V].x || ver >= gRamps[I - 1].x) return 0;
    bool lo = gRamps[V].x < 1e-7, hi = PI - gRamps[I - 1].x < 1e-7;     // Continue over the poles.
    int h = 0, k = 0;
    while (h + 2 < nh && hor >= gRamps[H + uint(h) + 1].x) h++;
    while (k + 2 < nv && ver >= gRamps[V + uint(k) + 1].x) k++;
    float fh = (hor - gRamps[H + uint(h)].x) / (gRamps[H + uint(h) + 1].x - gRamps[H + uint(h)].x), fv = (ver - gRamps[V + uint(k)].x) / (gRamps[V + uint(k) + 1].x - gRamps[V + uint(k)].x);
    // Cubic in the vertical direction, linear around.
    float4 s;
    for (int i = 0; i < 4; i++) {
        int q = k + i - 1;
        if (q < 0) q = lo ? 1 : 0;
        if (q >= nv) q = hi ? nv - 2 : nv - 1;
        s[i] = lerp(gRamps[I + uint(h * nv + q)].x, gRamps[I + uint((h + 1) * nv + q)].x, fh);
    }
    float a = 0.5 * (s.w - s.x) + 1.5 * (s.y - s.z), b = s.x - 2.5 * s.y + 2 * s.z - 0.5 * s.w, d = 0.5 * (s.z - s.x);
    return max(((a * fv + b) * fv + d) * fv + s.y, 0) * strength;
}

// Rays from materials.
float3 bevelNormal(Ctx c, float radius, uint samples, inout uint h)
{
    if (radius <= 0 || c.radius > 0 || c.diffuseDepth > 0) return c.N;
    float3 sum = 0;
    for (uint s = 0; s < samples; s++) {
        float3 N = c.Ng, T, B;
        basis(N, T, B);
        float u = randHash(h), pn, pt, pb;
        if (u < 0.5) { pn = 0.5; pt = pb = 0.25; }
        else if (u < 0.75) { float3 k = N; N = T; T = k; pn = pb = 0.25; pt = 0.5; }
        else { float3 k = N; N = B; B = k; pn = pt = 0.25; pb = 0.5; }
        float phi = TWO_PI * randHash(h), xi = randHash(h), x = 0.25;
        for (uint i = 0; i < 6; i++) { float x2 = x * x, n = 1 - x, g = 20 * x * n * n * n; if (g == 0) break; x = saturate(x - (10 * x2 - 20 * x2 * x + 15 * x2 * x2 - 4 * x2 * x2 * x - xi) / g); }
        float r = x * radius, hh = safeSqrt(radius * radius - r * r), diskPdf = max(radius - r, 1e-9);
        RayDesc ray;
        ray.Origin = c.P + N * hh + (T * cos(phi) + B * sin(phi)) * r; ray.Direction = -N; ray.TMin = 0; ray.TMax = 2 * hh;
        RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(gScene, RAY_FLAG_NONE, 0xff, ray);
        while (q.Proceed()) {
            uint tri = triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex());
            if (instanceObj(q.CandidateInstanceID(), tri) != c.obj) continue;
            Tri t = gTris[tri];
            float2 b = q.CandidateTriangleBarycentrics();
            float3 ng = cross(t.e1, t.e2), n = ng;
            if ((t.mat & PRIM_SMOOTH) != 0) n = octDecode(t.n0) * (1 - b.x - b.y) + octDecode(t.n1) * b.x + octDecode(t.n2) * b.y;
#if HAS_INSTANCES
            if ((t.mat & PRIM_LOCAL) != 0) { n = toWorldNormal(c.obj, n); ng = toWorldNormal(c.obj, ng); }
#endif
            n = safeNormalize(n); ng = safeNormalize(ng);
            float a = pn * abs(dot(N, ng)), e = pt * abs(dot(T, ng)), f = pb * abs(dot(B, ng));
            float dist = distance(ray.Origin + ray.Direction * q.CandidateTriangleRayT(), c.P), k = max(radius - dist, 0) / diskPdf;
            sum += a / max(a * a + e * e + f * f, 1e-12) * k * k * k * n;
        }
    }
    float l = dot(sum, sum);
    return l > 0 ? sum * rsqrt(l) * (c.backfacing ? -1 : 1) : c.N;
}
float occlusion(Ctx c, float3 N, float dist, uint samples, bool inside, bool local, inout uint h)
{
    if (dist <= 0) return 1;
    if (inside) N = -N;
    float3 T, B;
    basis(N, T, B);
    uint open = 0;
    for (uint s = 0; s < samples; s++) {
        float2 d = sampleDisk(float2(randHash(h), randHash(h)));
        RayDesc r;
        r.Direction = T * d.x + B * d.y + N * safeSqrt(1 - dot(d, d));
        r.Origin = offsetPoint(c.P, dot(r.Direction, c.Ng) > 0 ? c.Ng : -c.Ng, c.radius); r.TMin = 0; r.TMax = dist;
        RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(gScene, RAY_FLAG_NONE, local ? 0xff : RAY_SHADOW, r);
        while (q.Proceed()) {
            if (!local || instanceObj(q.CandidateInstanceID(), triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex())) == c.obj) q.CommitNonOpaqueTriangleHit();
        }
        if (q.CommittedStatus() == COMMITTED_NOTHING) open++;
    }
    return float(open) / float(max(samples, 1u));
}
struct RayHit { float hit, self, t; float3 P, N; }
RayHit raycast(Ctx c, float3 P, float3 D, float len, bool local)
{
    RayHit r = {};
    r.t = len;
    if (len <= 0) return r;
    RayDesc ray;
    ray.Origin = P; ray.Direction = D; ray.TMin = 0; ray.TMax = len;
    bool same = all(P == c.P);
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(gScene, RAY_FLAG_NONE, 0xff, ray);
    while (q.Proceed()) {
        uint tri = triIndex(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex());
        if ((!same || tri != c.tri) && (!local || instanceObj(q.CandidateInstanceID(), tri) == c.obj)) q.CommitNonOpaqueTriangleHit();
    }
    if (q.CommittedStatus() == COMMITTED_NOTHING) return r;
    uint tri = triIndex(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex()), obj = instanceObj(q.CommittedInstanceID(), tri);
    Ctx k = surfaceContext(gTris[tri], tri, obj, q.CommittedTriangleBarycentrics(), D);
    r.hit = 1; r.self = obj == c.obj ? 1 : 0; r.t = q.CommittedRayT(); r.P = k.P; r.N = k.N;
    return r;
}

// Points, hair and particles.
float3 sphereCenter(Ctx c)
{
    Tri t = gTris[c.tri];
#if HAS_INSTANCES
    if ((t.mat & PRIM_LOCAL) != 0) return toWorldPoint(c.obj, t.p0);
#endif
    return t.p0;
}
float pointRandom(Ctx c) { return gTris[c.tri].uv2.y; }
float3 strandNormal(Ctx c)
{
    float3 T = safeNormalize(gTris[c.tri].e1);
#if HAS_INSTANCES
    if ((gTris[c.tri].mat & PRIM_LOCAL) != 0) T = safeNormalize(toWorldDir(c.obj, T));
#endif
    return -safeNormalize(cross(T, cross(T, c.I)), c.N);
}
float4 particleValue(Ctx c, uint i) { int p = gObjects[c.obj].particle; return p < 0 ? float4(0) : gExtra[uint(p) + i]; }
float particleRandom(Ctx c) { int p = gObjects[c.obj].particle; return p < 0 ? 0 : float(jenkins(uint4(uint(gExtra[uint(p)].x), 0, 0, 0), 2)) * (1.0 / 4294967295.0); }

float3 tangentDisplacement(Ctx c, float3 d, float4 tangent)
{
    float3 N = toObjectNormal(c.obj, c.N), B = safeNormalize(cross(N, tangent.xyz)) * tangent.w;
    return toWorldDir(c.obj, tangent.xyz * d.x + N * d.y + B * d.z);
}
