// Shared types, resource bindings, random numbers and small math helpers.
// Included after the generated header that defines the scene specific constants.

static const float PI = 3.14159265358979;
static const float TWO_PI = 6.28318530717959;
static const float INV_PI = 0.318309886183791;
static const uint NONE = 0xffffffffu;

// Ray types, matching RayVisibility on the host.
static const uint RAY_CAMERA = 1, RAY_DIFFUSE = 2, RAY_GLOSSY = 4, RAY_TRANSMISSION = 8, RAY_VOLUME = 16, RAY_SHADOW = 32;
static const uint RAY_SINGULAR = 256;     // Not a type of its own: set in Ctx.ray after a mirror or clear glass.

struct Tri
{
    float3 p0; uint mat;    // Material in the low 16 bits, see the PRIM flags below.
    float3 e1; uint obj;
    float3 e2; uint light;  // Emitter index or NONE.
    float2 uv0, uv1, uv2;
    uint n0, n1, n2;        // Octahedral corner normals.
    uint t0, t1, t2;        // Octahedral tangents, sign in the lowest bit.
}
static const uint PRIM_SMOOTH = 0x10000;    // Smooth normals.
static const uint PRIM_LOCAL = 0x20000;     // In object space.
static const uint PRIM_SPHERE = 0x40000;    // Center p0, radius e1.x.
static const uint PRIM_CURVE = 0x80000;     // Piece of a curve from p0 to p0 + e1 with the radii e2.x and e2.y. uv0: UV of the curve,
                                            // uv1: relative position of both ends along the curve, uv2: its length and a random number.

struct Object
{
    float4 toWorld[3];
    float4 toObject[3];
    float random; float passIndex; uint flags; int particle;    // flags: 1 holdout, 2 shadow catcher. particle: index into gExtra or -1.
    float4 color;
    float3 generated; uint values;                              // Of the instance. values: attributes of the object in gExtra.
    float2 uv; uint receiverSet, blockerSet;                    // Light linking.
    uint2 lightSets, shadowSets;
    float cryptoObject, cryptoAsset; uint lightGroup, pad;
}

struct Material
{
    uint shader;
    uint params;            // Offset into gParams.
    uint flags;
    uint volumeShader;
}
static const uint MAT_TRANSPARENT = 1, MAT_EMISSIVE = 2, MAT_BUMP_CORRECTION = 4, MAT_VOLUME_VARIES = 16, MAT_DISPLACES = 32;

struct Light
{
    float3 pos; uint type;  // 0 point, 1 sun, 2 spot, 3 area, 4 world.
    float3 axisX; float radius;
    float3 axisY; float sizeX;
    float3 axisZ; float sizeY;   // Direction the light points at is -axisZ.
    float3 strength; uint flags; // 1: sphere, 2: casts shadow, 4: MIS, 8: ellipse.
    uint visibility; float spotAngle; float spotSmooth; float spread;
    uint2 lightSets, shadowSets;
    uint material, lightGroup, pad1, pad2;
}

struct Emitter          // Emissive triangle or analytic light inside a light group.
{
    uint index;         // Triangle index, or light index with the top bit set.
    float cdf;          // Cumulative probability inside the group.
    float pdf;
    uint group;
}

struct Group { uint first; uint count; float power; uint pad; }

struct Volume
{
    float3 bmin; uint mat;
    float3 bmax; uint gridBase;     // Offset into gGrids, one entry per attribute.
    int3 cells; uint cellBase;      // Majorant cells covering the bounds.
    float densityScale; uint visibility; float voxel; float step;   // step: size of the averaged cells.
    int3 coarse; uint coarseBase;   // With CHEAP_VOLUMES: averages, see csVolumeAverage.
}

struct Grid { float4 toTex[3]; uint tex; uint channels, pad1, pad2; }

struct Params
{
    float4x4 camToWorld;
    uint2 size; uint firstSample; uint sampleCount;
    float tanX, tanY, shiftX, shiftY;
    float clipStart, clipEnd, orthoX; uint cameraType;
    float focus, lensRadius; uint blades; float bladeRotation;
    float bladeRatio, orthoY; uint seed; uint training;
    float noiseThreshold, exposure; uint listed; uint medium;    // listed: only the pixels in gActive are sampled. medium: mesh volume around the camera.
    uint numTris, reorder, rowBegin, rowEnd;   // reorder: see SER in pathtrace.slang.
    float4x4 cameraEnd;     // Camera at the end of the current time slice.
    float lensEnd, focusEnd, mistStart, mistDepth;
}

[[vk::binding(0)]] RaytracingAccelerationStructure gScene;
[[vk::binding(1)]] RWStructuredBuffer<float4> gAccum;           // With ADAPTIVE a second image holds half of the samples.
[[vk::binding(2)]] StructuredBuffer<Tri> gTris;
[[vk::binding(3)]] StructuredBuffer<Object> gObjects;
[[vk::binding(4)]] StructuredBuffer<Material> gMaterials;
[[vk::binding(5)]] StructuredBuffer<float> gParams;
[[vk::binding(6)]] StructuredBuffer<Light> gLights;
[[vk::binding(7)]] StructuredBuffer<Emitter> gEmitters;
[[vk::binding(8)]] StructuredBuffer<Group> gGroups;
[[vk::binding(9)]] StructuredBuffer<Volume> gVolumes;
[[vk::binding(10)]] StructuredBuffer<Grid> gGrids;
[[vk::binding(11)]] RWStructuredBuffer<uint2> gVolCells;       // Majorant extinction and emission as floats, then what CHEAP_VOLUMES stores.
[[vk::binding(12)]] StructuredBuffer<float4> gAttr;
[[vk::binding(13)]] StructuredBuffer<float4> gRamps;
[[vk::binding(14)]] StructuredBuffer<float> gFilter;
[[vk::binding(15)]] RWStructuredBuffer<uint> gCells;           // Learned light selection.
[[vk::binding(16)]] RWStructuredBuffer<float4> gBake;
[[vk::binding(17)]] SamplerState gSamplers[8];                 // Wrap mode * 2 + linear.
[[vk::binding(18)]] SamplerState gLutSampler;
[[vk::binding(19)]] SamplerState gVolSampler;
[[vk::binding(20)]] ConstantBuffer<Params> gP;
struct TreeNode         // Light tree of Cycles, see src/render/LightTree.h.
{
    float3 bmin; float energy;
    float3 bmax; float cosO;
    float3 axis; float cosOE;
    uint kind, a, b; float cosEO;
}
[[vk::binding(21)]] StructuredBuffer<TreeNode> gTree;
struct Instance { uint base0, base1, obj, pad; }
[[vk::binding(22)]] StructuredBuffer<Instance> gInstances;
[[vk::binding(23)]] RWByteAddressBuffer gCellSums;
[[vk::binding(24)]] RWStructuredBuffer<uint> gActive;           // Number of unfinished pixels, then their indices.
[[vk::binding(25)]] RWStructuredBuffer<float4> gAux;            // With DENOISE: sums of albedo and camera space normal of each pixel.
[[vk::binding(26)]] StructuredBuffer<float4> gExtra;            // Attributes of objects and particles.
[[vk::binding(27)]] RWStructuredBuffer<float4> gPass;           // Render passes, PASS_STRIDE sums for each pixel.
[[vk::binding(28)]] StructuredBuffer<float> gWorldCdf;          // Rows, then the pixels of each row, of WORLD_W by WORLD_H.
[[vk::binding(0, 1)]] Texture2D<float4> gTex2D[];
[[vk::binding(0, 2)]] Texture3D<float> gTex3D[];

float sqr(float x) { return x * x; }
float3 sqr(float3 x) { return x * x; }
float maxc(float3 v) { return max(v.x, max(v.y, v.z)); }
float minc(float3 v) { return min(v.x, min(v.y, v.z)); }
float avg(float3 v) { return (v.x + v.y + v.z) * (1.0 / 3.0); }
float lum(float3 v) { return dot(v, float3(0.2126, 0.7152, 0.0722)); }
float safeSqrt(float x) { return sqrt(max(x, 0)); }
float safeDiv(float a, float b) { return b != 0 ? a / b : 0; }
float3 safeDiv(float3 a, float3 b) { return float3(safeDiv(a.x, b.x), safeDiv(a.y, b.y), safeDiv(a.z, b.z)); }
float3 safeNormalize(float3 v) { float l = dot(v, v); return l > 0 ? v * rsqrt(l) : v; }
float3 safeNormalize(float3 v, float3 f) { float l = dot(v, v); return l > 0 ? v * rsqrt(l) : f; }

void basis(float3 n, out float3 a, out float3 b)
{
    float s = n.z >= 0 ? 1.0 : -1.0;
    float k = -1.0 / (s + n.z);
    float m = n.x * n.y * k;
    a = float3(1 + s * n.x * n.x * k, s * m, -s * n.x);
    b = float3(m, s + n.y * n.y * k, -n.y);
}

float3 octDecode(uint p)
{
    float2 e = float2(int2(int(p << 16), int(p)) >> 16) * (1.0 / 32767.0);
    float3 v = float3(e, 1 - abs(e.x) - abs(e.y));
    float t = max(-v.z, 0);
    v.x += v.x >= 0 ? -t : t;
    v.y += v.y >= 0 ? -t : t;
    return normalize(v);
}

uint hash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    return x ^ (x >> 16);
}
uint hash(uint a, uint b) { return hash(a ^ (b * 0x9e3779b9u + 0x7f4a7c15u + (a << 6) + (a >> 2))); }

// Owen scrambled Sobol (0,2) sequence, decorrelated between dimension pairs by hashing.
uint lkOwen(uint x, uint seed)  // Input and output are bit reversed.
{
    x ^= x * 0x3d20adeau;
    x += seed;
    x *= (seed >> 16) | 1u;
    x ^= x * 0x05526c56u;
    x ^= x * 0x53a22864u;
    return x;
}

struct Rng
{
    uint seed;      // Per pixel.
    uint index;     // Sample index.
    uint dim;

    static Rng create(uint2 pixel, uint sample, uint seed)
    {
        Rng r;
        r.seed = hash(hash(pixel.x, pixel.y), seed);
        r.index = reversebits(sample);
        r.dim = 0;
        return r;
    }
    [mutating] float2 next2()
    {
        uint s = hash(seed + dim * 0x9e3779b9u);
        dim++;
        uint i = reversebits(lkOwen(index, s));             // Shuffled index.
        uint x = i;                                         // Bit reversed first Sobol dimension.
        uint y = i;                                         // Second one by a Pascal matrix.
        y ^= (y >> 1) & 0x55555555u;
        y ^= (y >> 2) & 0x33333333u;
        y ^= (y >> 4) & 0x0f0f0f0fu;
        y ^= (y >> 8) & 0x00ff00ffu;
        y ^= (y >> 16) & 0x0000ffffu;
        x = reversebits(lkOwen(x, s * 0x8da6b343u + 0x1b873593u));
        y = reversebits(lkOwen(y, s * 0xd8163841u + 0xcc9e2d51u));
        return float2(x >> 8, y >> 8) * (1.0 / 16777216.0);
    }
    [mutating] float next() { return next2().x; }
}

// Cheap independent random number for stochastic transparency and volume tracking.
float randHash(inout uint state)
{
    state = state * 747796405u + 2891336453u;
    uint w = ((state >> ((state >> 28) + 4)) ^ state) * 277803737u;
    return float(((w >> 22) ^ w) >> 8) * (1.0 / 16777216.0);
}

float2 sampleDisk(float2 u)
{
    float2 p = 2 * u - 1;
    if (p.x == 0 && p.y == 0) return 0;
    float r, phi;
    if (abs(p.x) > abs(p.y)) { r = p.x; phi = (PI / 4) * (p.y / p.x); }
    else { r = p.y; phi = PI / 2 - (PI / 4) * (p.x / p.y); }
    return r * float2(cos(phi), sin(phi));
}

float3 sampleCosine(float3 n, float2 u)
{
    float2 d = sampleDisk(u);
    float3 a, b;
    basis(n, a, b);
    return normalize(a * d.x + b * d.y + n * safeSqrt(1 - dot(d, d)));
}

// Moves a surface point off the surface, scaled to floating point precision.
float3 offsetRay(float3 p, float3 n)
{
    int3 oi = int3(256.0 * n);
    float3 pi = asfloat(asint(p) + select(p < 0, -oi, oi));
    return select(abs(p) < 1.0 / 32.0, p + n * (1.0 / 65536.0), pi);
}

// The same for a sphere of radius r, which can be smaller than the step above.
float3 offsetPoint(float3 p, float3 n, float r) { return r > 0 ? p + n * (r * 1e-3 + maxc(abs(p)) * 5e-7) : offsetRay(p, n); }

float powerHeuristic(float a, float b) { return a * a / max(a * a + b * b, 1e-37); }

// Everything a material can read at a surface or volume point.
struct Ctx
{
    float3 P;
    float3 Ng;          // Faces the viewer.
    float3 N;           // Smooth normal, faces the viewer.
    float3 I;           // Towards the viewer.
    float2 uv;
    float2 bary;
    uint tri;
    uint obj;
    uint vol;
    bool backfacing;
    uint ray;           // RAY_* of the incoming ray.
    float rayLength;
    float radius;       // Of a sphere or curve, 0 for triangles.
    uint depth, diffuseDepth, glossyDepth, transmissionDepth, transparentDepth, portalDepth;
#if HAS_DISPERSION
    float wavelength;   // In micrometers.
    float3 spectral;    // Color of it, one if the path is already limited to it.
#endif
#if HAS_LIGHT_TREES
    float3 lampP, lampN;    // Position and normal in the space of a lamp.
#endif
}

Texture2D<float4> tex2D(uint i) { return gTex2D[NonUniformResourceIndex(i)]; }
float lut(uint i, float x, float y, float z, float3 size)
{
    float3 t = (saturate(float3(x, y, z)) * (size - 1) + 0.5) / size;
    return gTex3D[i].SampleLevel(gLutSampler, t, 0);
}
