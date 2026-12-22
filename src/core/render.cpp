#include "render.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>
#include <thread>

namespace {

struct P {
    float x, y, z;  // screen x, screen y (down), view depth (larger = nearer the viewer)
};

inline float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Sub(const V3& a, const V3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 Cross(const V3& a, const V3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline V3 Norm(const V3& a) {
    float l = std::sqrt(Dot(a, a));
    return l > 0 ? V3{a.x / l, a.y / l, a.z / l} : V3{0, 0, 1};
}

// Lights in view space (x right, y up, z toward the viewer).
const V3 kKey = Norm({-0.45f, 0.65f, 0.62f});
const V3 kFill = Norm({0.70f, -0.15f, 0.45f});
const V3 kHalf = Norm({kKey.x, kKey.y, kKey.z + 1.f});

// How a flat triangle takes the light: its colour times `light`, plus `spec`.
struct Lit {
    float light, spec;
    uint32_t apply(float r, float g, float b) const {
        auto ch = [&](float c) { return uint32_t(std::clamp(c * light + spec, 0.f, 255.f)); };
        return 0xFF000000u | (ch(r) << 16) | (ch(g) << 8) | ch(b);
    }
};

Lit Light(V3 n) {
    bool back = n.z < 0;
    if (back) n = {-n.x, -n.y, -n.z};
    float d1 = std::max(0.f, Dot(n, kKey));
    float d2 = std::max(0.f, Dot(n, kFill));
    float sky = 0.5f + 0.5f * n.y;
    float I = 0.30f + 0.58f * d1 + 0.16f * d2 + 0.12f * sky;
    float sh = std::max(0.f, Dot(n, kHalf));
    float spec = 0.20f * std::pow(sh, 40.f) * 255.f;
    if (back) I *= 0.6f;  // looking at the inside of an open mesh
    return {I, spec};
}

uint32_t Shade(uint32_t base, const Lit& lit) {
    float r = float((base >> 16) & 255), g = float((base >> 8) & 255), b = float(base & 255);
    float lum = 0.3f * r + 0.59f * g + 0.11f * b;
    if (lum < 70.f) {  // keep black filament readable
        r = r * 0.6f + 62.f;
        g = g * 0.6f + 62.f;
        b = b * 0.6f + 62.f;
    }
    return lit.apply(r, g, b);
}

// ---- Pictures. src/gpu/shaders.hlsl does the same sums; keep them in step.

int WrapAt(int i, int n, Wrap w) {
    if (i < 0) return w == Wrap::Repeat ? n - 1 : 0;
    if (i >= n) return w == Wrap::Repeat ? 0 : n - 1;
    return i;
}

float WrapCoord(float t, Wrap w) {
    if (w == Wrap::Clamp) return std::clamp(t, 0.f, 1.f);
    if (w == Wrap::Repeat) return t - std::floor(t);
    t = t * 0.5f - std::floor(t * 0.5f);
    return t > 0.5f ? 2 - 2 * t : 2 * t;
}

// One triangle's picture, at the half-size copy whose pixels are nearest in size to the screen's. The
// view has no perspective, so one copy suits the whole triangle.
struct Sampler {
    const uint32_t* px = nullptr;
    int w = 0, h = 0;
    Wrap wu = Wrap::Repeat, wv = Wrap::Repeat;
    float cutoff = 0, tint[3] = {1, 1, 1};

    Sampler(const Image& im, const Material& m, uint32_t color, V2 a, V2 b, V2 c, float screenArea2) {
        const float texels = std::fabs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) * float(im.w) * float(im.h);
        const float lod = 0.5f * std::log2(std::max(texels, 1e-12f) / std::max(screenArea2, 1e-12f)) + 0.5f;
        const int level = int(std::clamp(lod, 0.f, float(im.levels - 1)));
        px = im.px.data();
        w = int(im.w);
        h = int(im.h);
        for (int l = 0; l < level; l++) {
            px += size_t(w) * h;
            w = std::max(1, w / 2);
            h = std::max(1, h / 2);
        }
        wu = m.wrapU;
        wv = m.wrapV;
        cutoff = m.cutoff * 255;
        if (m.tinted && color)
            for (int s = 0; s < 3; s++) tint[s] = float(color >> (16 - 8 * s) & 255) / 255;
    }

    // False = nothing here: the picture is see-through at this point.
    bool at(float u, float v, float (&rgb)[3]) const {
        const float x = WrapCoord(u, wu) * w - 0.5f, y = WrapCoord(v, wv) * h - 0.5f;
        const float fx = std::floor(x), fy = std::floor(y), tx = x - fx, ty = y - fy;
        const int x0 = WrapAt(int(fx), w, wu), x1 = WrapAt(int(fx) + 1, w, wu);
        const int y0 = WrapAt(int(fy), h, wv), y1 = WrapAt(int(fy) + 1, h, wv);
        const uint32_t p[4] = {px[size_t(y0) * w + x0], px[size_t(y0) * w + x1], px[size_t(y1) * w + x0], px[size_t(y1) * w + x1]};
        const float k[4] = {(1 - tx) * (1 - ty), tx * (1 - ty), (1 - tx) * ty, tx * ty};
        float c[4] = {};
        for (int i = 0; i < 4; i++)
            for (int s = 0; s < 4; s++) c[s] += k[i] * float(p[i] >> (24 - 8 * s) & 255);
        if (c[0] < cutoff) return false;
        for (int s = 0; s < 3; s++) rgb[s] = c[s + 1] * tint[s] * 0.9f + 20.f;  // dark pictures stay readable
        return true;
    }
};

struct Target {
    int W, H;
    std::vector<float> z;
    std::vector<uint32_t> c;
};

void RasterBand(const Mesh& m, const std::vector<P>& pv, float scale, uint32_t defColor, Target& t, int band0,
                int band1) {
    const size_t tris = m.triCount();
    const bool hasColor = !m.triColor.empty(), hasPictures = !m.triMat.empty();
    const int W = t.W;
    for (size_t i = 0; i < tris; i++) {
        const P& A = pv[m.idx[i * 3]];
        const P& B = pv[m.idx[i * 3 + 1]];
        const P& C = pv[m.idx[i * 3 + 2]];
        float minx = std::min({A.x, B.x, C.x}), maxx = std::max({A.x, B.x, C.x});
        float miny = std::min({A.y, B.y, C.y}), maxy = std::max({A.y, B.y, C.y});
        int x0 = std::max(0, int(std::ceil(minx - 0.5f)));
        int x1 = std::min(W - 1, int(std::floor(maxx - 0.5f)));
        int y0 = std::max(band0, int(std::ceil(miny - 0.5f)));
        int y1 = std::min(band1 - 1, int(std::floor(maxy - 0.5f)));
        if (x0 > x1 || y0 > y1) continue;
        // Doubles: on long thin triangles, float rounding here is as big as the triangle is wide, and
        // the wrong depths show up as streaks across flat faces.
        const double ax = A.x, ay = A.y, bx = B.x, by = B.y, cx = C.x, cy = C.y;
        const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (std::fabs(area) < 1e-12) continue;
        const double inv = 1 / area;

        // Normal from screen-space edges: screen y points down, so flip it; depth scaled to pixels.
        V3 e1{B.x - A.x, -(B.y - A.y), (B.z - A.z) * scale};
        V3 e2{C.x - A.x, -(C.y - A.y), (C.z - A.z) * scale};
        uint32_t base = defColor;
        if (hasColor && m.triColor[i]) base = m.triColor[i];
        const V3 cross = Cross(e1, e2);
        const Lit lit = Light(Norm(cross));
        const uint32_t col = Shade(base, lit);
        std::optional<Sampler> pic;
        V2 ta{}, tb{}, tc{};
        if (hasPictures && m.triMat[i]) {
            const Material& mat = m.materials[m.triMat[i] - 1];
            const Image& im = m.images[mat.image];
            if (im.levels) {
                ta = m.uv[m.idx[i * 3]];
                tb = m.uv[m.idx[i * 3 + 1]];
                tc = m.uv[m.idx[i * 3 + 2]];
                pic.emplace(im, mat, hasColor ? m.triColor[i] : 0, ta, tb, tc, std::fabs(cross.z));
            }
        }

        const double d0x = -(cy - by) * inv, d1x = -(ay - cy) * inv;
        for (int py = y0; py <= y1; py++) {
            const double fy = py + 0.5, fx = x0 + 0.5;
            double w0 = ((cx - bx) * (fy - by) - (cy - by) * (fx - bx)) * inv;
            double w1 = ((ax - cx) * (fy - cy) - (ay - cy) * (fx - cx)) * inv;
            size_t row = size_t(py) * W;
            for (int px = x0; px <= x1; px++, w0 += d0x, w1 += d1x) {
                const double w2 = 1 - w0 - w1;
                if (w0 < -1e-6 || w1 < -1e-6 || w2 < -1e-6) continue;
                const float z = float(w0 * A.z + w1 * B.z + w2 * C.z);
                size_t k = row + px;
                if (z > t.z[k]) {
                    uint32_t c = col;
                    if (pic) {
                        float rgb[3];
                        if (!pic->at(float(w0 * ta.x + w1 * tb.x + w2 * tc.x), float(w0 * ta.y + w1 * tb.y + w2 * tc.y), rgb)) continue;
                        c = lit.apply(rgb[0], rgb[1], rgb[2]);
                    }
                    t.z[k] = z;
                    t.c[k] = c;
                }
            }
        }
    }
}

inline uint32_t Darken(uint32_t c, float f) {
    uint32_t r = uint32_t(((c >> 16) & 255) * f), g = uint32_t(((c >> 8) & 255) * f), b = uint32_t((c & 255) * f);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

}  // namespace

Camera MakeCamera(const Mesh& mesh, const Bounds& bounds, const ViewParams& view, int W, int H) {
    Camera k{};
    k.center = {(bounds.min.x + bounds.max.x) * 0.5f, (bounds.min.y + bounds.max.y) * 0.5f,
                (bounds.min.z + bounds.max.z) * 0.5f};
    float R = 0.5f * std::sqrt(Dot(Sub(bounds.max, bounds.min), Sub(bounds.max, bounds.min)));
    if (R <= 0) R = 1;
    float cp = std::cos(view.pitch), sp = std::sin(view.pitch);
    float cy = std::cos(view.yaw), sy = std::sin(view.yaw);
    k.eye = {cp * cy, cp * sy, sp};
    k.right = {-sy, cy, 0};
    k.up = Cross(k.right, V3{-k.eye.x, -k.eye.y, -k.eye.z});

    const float minDim = float(std::min(W, H));
    if (view.tightFit) {
        float mnx = FLT_MAX, mny = FLT_MAX, mxx = -FLT_MAX, mxy = -FLT_MAX;
        for (uint32_t i : mesh.idx) {
            V3 d = Sub(mesh.verts[i], k.center);
            float x = Dot(d, k.right), y = Dot(d, k.up);
            mnx = std::min(mnx, x);
            mxx = std::max(mxx, x);
            mny = std::min(mny, y);
            mxy = std::max(mxy, y);
        }
        float ex = std::max(mxx - mnx, 1e-6f), ey = std::max(mxy - mny, 1e-6f);
        k.scale = std::min(W * 0.86f / ex, H * 0.86f / ey);
        k.ox = (mnx + mxx) * 0.5f;
        k.oy = (mny + mxy) * 0.5f;
    } else {
        k.scale = minDim * 0.46f / R;
    }
    k.scale *= view.zoom;
    k.cx = W * 0.5f + view.panX * minDim;
    k.cy = H * 0.5f + view.panY * minDim;
    return k;
}

void RenderMesh(const Mesh& mesh, const Bounds& bounds, const ViewParams& view, const RenderOptions& opt,
                std::vector<uint32_t>& out) {
    const int ss = std::clamp(opt.supersample, 1, 4);
    const int W = opt.width * ss, H = opt.height * ss;
    out.assign(size_t(std::max(0, opt.width)) * std::max(0, opt.height), 0);
    if (!bounds.valid || mesh.empty() || opt.width <= 0 || opt.height <= 0) return;

    const Camera cam = MakeCamera(mesh, bounds, view, W, H);
    const float s = cam.scale;
    std::vector<P> pv(mesh.verts.size());
    for (size_t i = 0; i < pv.size(); i++) {
        V3 d = Sub(mesh.verts[i], cam.center);
        pv[i] = {cam.cx + (Dot(d, cam.right) - cam.ox) * s, cam.cy - (Dot(d, cam.up) - cam.oy) * s, Dot(d, cam.eye)};
    }

    Target t{W, H, std::vector<float>(size_t(W) * H, -FLT_MAX), std::vector<uint32_t>(size_t(W) * H, 0)};

    unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 16u);
    if (mesh.triCount() < 4000 || size_t(W) * H < 128 * 128) threads = 1;
    if (threads == 1) {
        RasterBand(mesh, pv, s, opt.defaultColor, t, 0, H);
    } else {
        std::vector<std::thread> pool;
        int band = (H + int(threads) - 1) / int(threads);
        for (unsigned k = 0; k < threads; k++) {
            int b0 = int(k) * band, b1 = std::min(H, b0 + band);
            if (b0 >= b1) break;
            pool.emplace_back(RasterBand, std::cref(mesh), std::cref(pv), s, opt.defaultColor, std::ref(t), b0, b1);
        }
        for (auto& th : pool) th.join();
    }

    if (opt.outlines) {
        // Ink lines: silhouettes against the background, and creases or occlusions where depth bends sharply.
        const int d = std::max(1, ss / 2);
        const float creaseThr = 2.8f / s;  // world units; s is pixels per unit
        std::vector<uint32_t> inked = t.c;
        for (int y = d; y < H - d; y++)
            for (int x = d; x < W - d; x++) {
                size_t k = size_t(y) * W + x;
                if (!t.c[k]) continue;
                float z = t.z[k];
                float zl = t.z[k - d], zr = t.z[k + d], zu = t.z[k - size_t(d) * W], zd = t.z[k + size_t(d) * W];
                if (zl == -FLT_MAX || zr == -FLT_MAX || zu == -FLT_MAX || zd == -FLT_MAX) {
                    inked[k] = Darken(t.c[k], 0.45f);
                    continue;
                }
                float lx = std::fabs(zl + zr - 2 * z), ly = std::fabs(zu + zd - 2 * z);
                float lap = std::max(lx, ly) / float(d);
                if (lap > creaseThr * 6) inked[k] = Darken(t.c[k], 0.45f);
                else if (lap > creaseThr) inked[k] = Darken(t.c[k], 0.72f);
            }
        t.c.swap(inked);
    }

    // Box-filter down to the output size, producing premultiplied alpha from coverage.
    const int n = ss * ss;
    for (int y = 0; y < opt.height; y++)
        for (int x = 0; x < opt.width; x++) {
            uint32_t r = 0, g = 0, b = 0, cov = 0;
            for (int j = 0; j < ss; j++) {
                const uint32_t* row = &t.c[size_t(y * ss + j) * W + size_t(x) * ss];
                for (int i = 0; i < ss; i++) {
                    uint32_t v = row[i];
                    if (!v) continue;
                    cov++;
                    r += (v >> 16) & 255;
                    g += (v >> 8) & 255;
                    b += v & 255;
                }
            }
            if (!cov) continue;
            uint32_t a = (cov * 255 + n / 2) / n;
            out[size_t(y) * opt.width + x] = (a << 24) | ((r / n) << 16) | ((g / n) << 8) | (b / n);
        }
}

float FitZoom(const Mesh& mesh, const Bounds& bounds, const ViewParams& view, int w, int h) {
    if (!bounds.valid || w <= 0 || h <= 0) return 1.f;
    V3 c{(bounds.min.x + bounds.max.x) * 0.5f, (bounds.min.y + bounds.max.y) * 0.5f,
         (bounds.min.z + bounds.max.z) * 0.5f};
    float R = 0.5f * std::sqrt(Dot(Sub(bounds.max, bounds.min), Sub(bounds.max, bounds.min)));
    if (R <= 0) return 1.f;
    float cp = std::cos(view.pitch), sp = std::sin(view.pitch);
    float cy = std::cos(view.yaw), sy = std::sin(view.yaw);
    V3 eye{cp * cy, cp * sy, sp};
    V3 right{-sy, cy, 0};
    V3 up = Cross(right, V3{-eye.x, -eye.y, -eye.z});
    float mx = 1e-6f, my = 1e-6f;
    size_t step = std::max<size_t>(1, mesh.idx.size() / 600000);  // a sample is plenty for big meshes
    for (size_t k = 0; k < mesh.idx.size(); k += step) {
        V3 d = Sub(mesh.verts[mesh.idx[k]], c);
        mx = std::max(mx, std::fabs(Dot(d, right)));
        my = std::max(my, std::fabs(Dot(d, up)));
    }
    float sphere = std::min(w, h) * 0.46f / R;
    float tight = std::min(w * 0.42f / mx, h * 0.40f / my);
    return std::clamp(tight / sphere, 0.5f, 4.f);
}

void CompositeOver(std::vector<uint32_t>& px, uint32_t bg) {
    uint32_t br = (bg >> 16) & 255, bgc = (bg >> 8) & 255, bb = bg & 255;
    for (auto& p : px) {
        uint32_t a = p >> 24, ia = 255 - a;
        uint32_t r = ((p >> 16) & 255) + (br * ia + 127) / 255;
        uint32_t g = ((p >> 8) & 255) + (bgc * ia + 127) / 255;
        uint32_t b = (p & 255) + (bb * ia + 127) / 255;
        p = 0xFF000000u | (std::min(r, 255u) << 16) | (std::min(g, 255u) << 8) | std::min(b, 255u);
    }
}
