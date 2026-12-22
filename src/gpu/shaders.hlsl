#pragma warning(disable : 3556)  // integer division is slow: only a few per pixel here
// Draws the same picture as core/render.cpp: flat shading, a colour or picture per triangle, ink outlines,
// then a box filter down to the output size. Keep the two in step (tests: gpu_*).
cbuffer Frame : register(b0) {
    float3 right;  float sx;       // view axes in model space; view units to clip space
    float3 up;     float sy;
    float3 eye;    float dz;       // depth = 0.5 + dz * height toward the viewer
    float3 center; float ox;
    float oy; float crease; uint defColor; uint hasColor;
    int2 size; int ss; int outlines;
    float scale2; uint hasPictures; uint2 unusedFrame;  // scale2: pixels per square model unit
};
cbuffer Draw : register(b1) { uint firstTri; uint3 unused; };

Buffer<float> Verts : register(t0);  // x, y, z, x, ...: not every card can read float3
Buffer<uint> Index : register(t1);
Buffer<uint> TriColor : register(t2);
Texture2D<float4> Color : register(t3);
Texture2D<float> Depth : register(t4);
Buffer<float2> Uv : register(t5);
Buffer<uint> TriMat : register(t6);     // 1 + material, 0 = plain colour
Buffer<uint4> Mats : register(t7);      // two each: {first texel, w, h, levels}, {wrapU | wrapV << 2, cutoff, tinted, 0}
Buffer<uint> Texels : register(t8);     // 0xAARRGGBB, each half-size copy after the last

float3 View(float3 p) {
    float3 d = p - center;
    return float3(dot(d, right), dot(d, up), dot(d, eye));
}

float3 Corner(uint i) {
    uint v = Index[i] * 3;
    return View(float3(Verts[v], Verts[v + 1], Verts[v + 2]));
}

struct Corners {
    float4 pos : SV_Position;
    noperspective float2 uv : UV;
};

Corners MeshVS(float3 p : POSITION, uint id : SV_VertexID) {
    float3 v = View(p);
    Corners o;
    o.pos = float4(v.x * sx + ox, v.y * sy + oy, 0.5 + v.z * dz, 1);
    o.uv = hasPictures ? Uv[id] : 0;
    return o;
}

int WrapAt(int i, int n, uint mode) {
    if (i < 0) return mode == 0 ? n - 1 : 0;
    if (i >= n) return mode == 0 ? 0 : n - 1;
    return i;
}

float WrapCoord(float t, uint mode) {
    if (mode == 1) return saturate(t);
    if (mode == 0) return t - floor(t);
    t = t * 0.5 - floor(t * 0.5);
    return t > 0.5 ? 2 - 2 * t : 2 * t;
}

float4 Texel(uint at) {
    uint c = Texels[at];
    return float4((c >> 16) & 255, (c >> 8) & 255, c & 255, c >> 24);
}

// The picture at uv, 0..255. Sampler in core/render.cpp explains the steps.
float4 Picture(uint4 im, uint modes, float2 uv, uint tri3, float screenArea2) {
    float2 a = Uv[Index[tri3]], b = Uv[Index[tri3 + 1]], c = Uv[Index[tri3 + 2]];
    float texels = abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) * im.y * im.z;
    int level = int(clamp(0.5 * log2(max(texels, 1e-12) / max(screenArea2, 1e-12)) + 0.5, 0, float(im.w) - 1));
    uint first = im.x;
    int w = im.y, h = im.z;
    [loop] for (int l = 0; l < level; l++) {
        first += uint(w) * uint(h);
        w = max(1, w >> 1);
        h = max(1, h >> 1);
    }
    uint mu = modes & 3, mv = modes >> 2;
    float2 p = float2(WrapCoord(uv.x, mu) * w, WrapCoord(uv.y, mv) * h) - 0.5;
    float2 f = floor(p), t = p - f;
    uint x0 = WrapAt(int(f.x), w, mu), x1 = WrapAt(int(f.x) + 1, w, mu);
    uint y0 = first + WrapAt(int(f.y), h, mv) * w, y1 = first + WrapAt(int(f.y) + 1, h, mv) * w;
    return lerp(lerp(Texel(y0 + x0), Texel(y0 + x1), t.x), lerp(Texel(y1 + x0), Texel(y1 + x1), t.x), t.y);
}

static const float3 kKey = normalize(float3(-0.45, 0.65, 0.62));
static const float3 kFill = normalize(float3(0.70, -0.15, 0.45));
static const float3 kHalf = normalize(kKey + float3(0, 0, 1));

float4 MeshPS(Corners i, uint prim : SV_PrimitiveID) : SV_Target {
    uint t = firstTri + prim;
    float3 a = Corner(t * 3), b = Corner(t * 3 + 1), c = Corner(t * 3 + 2);
    float3 n = cross(b - a, c - a);
    float len = length(n), area2 = abs(n.z) * scale2;
    n = len > 0 ? n / len : float3(0, 0, 1);
    bool back = n.z < 0;
    if (back) n = -n;

    uint own = hasColor ? TriColor[t] : 0;
    uint base = own ? own : defColor;
    float3 rgb = float3((base >> 16) & 255, (base >> 8) & 255, base & 255);
    if (dot(rgb, float3(0.3, 0.59, 0.11)) < 70) rgb = rgb * 0.6 + 62;
    uint mat = hasPictures ? TriMat[t] : 0;
    if (mat) {
        uint4 how = Mats[mat * 2 - 1];
        float4 c = Picture(Mats[mat * 2 - 2], how.x, i.uv, t * 3, area2);
        if (c.a < asfloat(how.y)) discard;
        float3 tint = how.z && own ? float3((own >> 16) & 255, (own >> 8) & 255, own & 255) / 255 : 1;
        rgb = c.rgb * tint * 0.9 + 20;
    }
    float light = 0.30 + 0.58 * max(0, dot(n, kKey)) + 0.16 * max(0, dot(n, kFill)) + 0.12 * (0.5 + 0.5 * n.y);
    float spec = 0.20 * pow(max(0, dot(n, kHalf)), 40) * 255;
    if (back) light *= 0.6;
    return float4(floor(clamp(rgb * light + spec, 0, 255)) / 255, 1);
}

float4 FullVS(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1);
}

// One supersampled pixel, 0..255, darkened where an outline runs through it.
float3 Inked(int2 p, float z) {
    float3 c = round(Color.Load(int3(p, 0)).rgb * 255);
    int d = max(1, ss / 2);
    if (!outlines || any(p < d) || any(p >= size - d)) return c;
    float l = Depth.Load(int3(p.x - d, p.y, 0)), r = Depth.Load(int3(p.x + d, p.y, 0));
    float u = Depth.Load(int3(p.x, p.y - d, 0)), w = Depth.Load(int3(p.x, p.y + d, 0));
    if (l == 0 || r == 0 || u == 0 || w == 0) return floor(c * 0.45);
    float lap = max(abs(l + r - 2 * z), abs(u + w - 2 * z)) / d;
    return lap > crease * 6 ? floor(c * 0.45) : lap > crease ? floor(c * 0.72) : c;
}

float4 FilterPS(float4 pos : SV_Position) : SV_Target {
    int2 at = int2(pos.xy) * ss;
    float3 sum = 0;
    int cov = 0, n = ss * ss;
    for (int y = 0; y < ss; y++)
        for (int x = 0; x < ss; x++) {
            int2 p = at + int2(x, y);
            float z = Depth.Load(int3(p, 0));
            if (z == 0) continue;  // nothing drawn here
            cov++;
            sum += Inked(p, z);
        }
    return float4(floor(sum / n + 0.001), (cov * 255 + n / 2) / n) / 255;
}
