#include "gpu.h"

#include <windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "FilterPS.h"
#include "FullVS.h"
#include "MeshPS.h"
#include "MeshVS.h"

using Microsoft::WRL::ComPtr;

namespace {

// Windows resets a graphics card that is stuck on one batch of work for about two seconds, which
// blanks the whole desktop for a moment. A model file must not be able to cause that, so work goes
// out in batches of limited size, estimated from the triangles' area, and frames have a time limit.
constexpr size_t kBlock = 1024;             // triangles per area estimate
constexpr double kBatchPixels = 4e8;        // drawn pixels per batch
constexpr double kPictureCost = 4;          // a pixel with a picture takes about this many plain ones
constexpr size_t kBatchTris = 2'000'000;
constexpr double kMaxLayers = 3000;         // average depth of overdraw no real model comes near
constexpr uint64_t kMaxBytes = 1536ull << 20;
constexpr DWORD kMaxFrameMs = 1500;

struct FrameData {
    float right[3], sx, up[3], sy, eye[3], dz, center[3], ox, oy, crease;
    uint32_t defColor, hasColor;
    int32_t size[2], ss, outlines;
    float scale2;
    uint32_t hasPictures, unused[2];
};
static_assert(sizeof(FrameData) == 112);

void Set(float (&to)[3], const V3& v) {
    to[0] = v.x;
    to[1] = v.y;
    to[2] = v.z;
}

double Area(const V3& a, const V3& b, const V3& c) {
    double ux = double(b.x) - a.x, uy = double(b.y) - a.y, uz = double(b.z) - a.z;
    double vx = double(c.x) - a.x, vy = double(c.y) - a.y, vz = double(c.z) - a.z;
    double x = uy * vz - uz * vy, y = uz * vx - ux * vz, z = ux * vy - uy * vx;
    return 0.5 * std::sqrt(x * x + y * y + z * z);
}

HRESULT CreateDevice(D3D_DRIVER_TYPE type, ID3D11Device** dev, ID3D11DeviceContext** ctx) {
    // Loaded on first use, and only from System32: thumbnails and other programs never need it.
    static const auto create = [] {
        HMODULE m = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return m ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(m, "D3D11CreateDevice")) : nullptr;
    }();
    if (!create) return E_NOTIMPL;
    const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
    return create(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &want, 1, D3D11_SDK_VERSION, dev, nullptr, ctx);
}

}  // namespace

struct GpuRenderer::Impl {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> meshVs, fullVs;
    ComPtr<ID3D11PixelShader> meshPs, filterPs;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depthOn, depthOff;
    ComPtr<ID3D11Buffer> verts, index, color, frameCb, drawCb;
    ComPtr<ID3D11ShaderResourceView> vertsSrv, indexSrv, colorSrv, uvSrv, triMatSrv, matsSrv, texelsSrv;
    ComPtr<ID3D11Query> done;

    // Sized for the last frame.
    int W = 0, H = 0, w = 0, h = 0;
    ComPtr<ID3D11RenderTargetView> bigRtv, outRtv;
    ComPtr<ID3D11ShaderResourceView> bigSrv, depthSrv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11Texture2D> outTex, staging;

    Bounds bounds;
    float radius = 1;
    size_t tris = 0;
    std::vector<double> blockArea;

    bool buffer(const void* data, uint64_t bytes, UINT bind, DXGI_FORMAT fmt, UINT stride, ComPtr<ID3D11Buffer>& b,
                ComPtr<ID3D11ShaderResourceView>& srv) {
        D3D11_BUFFER_DESC d{UINT(bytes), D3D11_USAGE_IMMUTABLE, bind | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA init{data, 0, 0};
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = fmt;
        v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        v.Buffer.NumElements = UINT(bytes / stride);
        return SUCCEEDED(dev->CreateBuffer(&d, &init, &b)) && SUCCEEDED(dev->CreateShaderResourceView(b.Get(), &v, &srv));
    }

    // The pictures, all in one buffer, so that every triangle can still be drawn in one go.
    bool pictures(const Mesh& m) {
        std::vector<uint64_t> first;
        uint64_t total = 0;
        for (const Image& im : m.images) {
            first.push_back(total);
            total += im.px.size();
        }
        if (!total || total * 4 > UINT_MAX) return false;
        std::vector<uint32_t> mats;
        for (const Material& k : m.materials) {
            const Image& im = m.images[k.image];
            const float cutoff = k.cutoff * 255;
            uint32_t bits;
            std::memcpy(&bits, &cutoff, 4);
            mats.insert(mats.end(), {uint32_t(first[k.image]), im.w, im.h, im.levels, uint32_t(k.wrapU) | uint32_t(k.wrapV) << 2,
                                     bits, k.tinted ? 1u : 0u, 0u});
        }
        ComPtr<ID3D11Buffer> uv, tri, mat, tex;
        const D3D11_BUFFER_DESC d{UINT(total * 4), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_UINT;
        v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        v.Buffer.NumElements = UINT(total);
        if (FAILED(dev->CreateBuffer(&d, nullptr, &tex)) || FAILED(dev->CreateShaderResourceView(tex.Get(), &v, &texelsSrv))) return false;
        for (size_t i = 0; i < m.images.size(); i++) {
            const size_t n = m.images[i].px.size();
            if (!n) continue;
            const D3D11_BOX box{UINT(first[i] * 4), 0, 0, UINT((first[i] + n) * 4), 1, 1};
            ctx->UpdateSubresource(tex.Get(), 0, &box, m.images[i].px.data(), 0, 0);
        }
        return buffer(m.uv.data(), m.uv.size() * 8ull, 0, DXGI_FORMAT_R32G32_FLOAT, 8, uv, uvSrv) &&
               buffer(m.triMat.data(), m.triMat.size() * 4ull, 0, DXGI_FORMAT_R32_UINT, 4, tri, triMatSrv) &&
               buffer(mats.data(), mats.size() * 4ull, 0, DXGI_FORMAT_R32G32B32A32_UINT, 16, mat, matsSrv);
    }

    bool init(const Mesh& m, const Bounds& b, bool allowSoftware) {
        tris = m.triCount();
        uint64_t bytes = uint64_t(m.verts.size()) * 12 + uint64_t(m.idx.size()) * 4 + uint64_t(m.triColor.size()) * 4 +
                         uint64_t(m.uv.size()) * 8 + uint64_t(m.triMat.size()) * 4;
        for (const Image& im : m.images) bytes += uint64_t(im.px.size()) * 4;
        if (!tris || !b.valid || bytes > kMaxBytes) return false;
        bounds = b;
        const double dx = double(b.max.x) - b.min.x, dy = double(b.max.y) - b.min.y, dz = double(b.max.z) - b.min.z;
        radius = float(0.5 * std::sqrt(dx * dx + dy * dy + dz * dz));
        if (!(radius > 0) || !std::isfinite(radius)) return false;

        double total = 0;
        blockArea.reserve(tris / kBlock + 1);
        for (size_t t = 0; t < tris; t += kBlock) {
            double sum = 0;
            for (size_t k = t; k < std::min(tris, t + kBlock); k++)
                sum += Area(m.verts[m.idx[k * 3]], m.verts[m.idx[k * 3 + 1]], m.verts[m.idx[k * 3 + 2]]);
            blockArea.push_back(sum);
            total += sum;
        }
        if (!(total / (3.14159 * radius * radius) < kMaxLayers)) return false;

        if (FAILED(CreateDevice(D3D_DRIVER_TYPE_HARDWARE, &dev, &ctx)) &&
            (!allowSoftware || FAILED(CreateDevice(D3D_DRIVER_TYPE_WARP, &dev, &ctx))))
            return false;

        const D3D11_INPUT_ELEMENT_DESC in{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        D3D11_DEPTH_STENCIL_DESC ds{};
        if (FAILED(dev->CreateDepthStencilState(&ds, &depthOff))) return false;
        ds.DepthEnable = TRUE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        ds.DepthFunc = D3D11_COMPARISON_GREATER;
        D3D11_BUFFER_DESC cb{sizeof(FrameData), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        D3D11_BUFFER_DESC cb2 = cb;
        cb2.ByteWidth = 16;
        const D3D11_QUERY_DESC q{D3D11_QUERY_EVENT, 0};
        if (FAILED(dev->CreateVertexShader(g_MeshVS, sizeof(g_MeshVS), nullptr, &meshVs)) ||
            FAILED(dev->CreateVertexShader(g_FullVS, sizeof(g_FullVS), nullptr, &fullVs)) ||
            FAILED(dev->CreatePixelShader(g_MeshPS, sizeof(g_MeshPS), nullptr, &meshPs)) ||
            FAILED(dev->CreatePixelShader(g_FilterPS, sizeof(g_FilterPS), nullptr, &filterPs)) ||
            FAILED(dev->CreateInputLayout(&in, 1, g_MeshVS, sizeof(g_MeshVS), &layout)) ||
            FAILED(dev->CreateRasterizerState(&rs, &raster)) || FAILED(dev->CreateDepthStencilState(&ds, &depthOn)) ||
            FAILED(dev->CreateBuffer(&cb, nullptr, &frameCb)) || FAILED(dev->CreateBuffer(&cb2, nullptr, &drawCb)) ||
            FAILED(dev->CreateQuery(&q, &done)))
            return false;

        return buffer(m.verts.data(), m.verts.size() * 12ull, D3D11_BIND_VERTEX_BUFFER, DXGI_FORMAT_R32_FLOAT, 4, verts, vertsSrv) &&
               buffer(m.idx.data(), m.idx.size() * 4ull, D3D11_BIND_INDEX_BUFFER, DXGI_FORMAT_R32_UINT, 4, index, indexSrv) &&
               (m.triColor.empty() || buffer(m.triColor.data(), m.triColor.size() * 4ull, 0, DXGI_FORMAT_R32_UINT, 4, color, colorSrv)) &&
               (m.triMat.empty() || pictures(m));
    }

    bool targets(int newW, int newH, int neww, int newh) {
        if (newW != W || newH != H) {
            W = H = 0;
            bigRtv.Reset(); bigSrv.Reset(); dsv.Reset(); depthSrv.Reset();
            ComPtr<ID3D11Texture2D> t, z;
            D3D11_TEXTURE2D_DESC d{UINT(newW), UINT(newH), 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &t)) || FAILED(dev->CreateRenderTargetView(t.Get(), nullptr, &bigRtv)) ||
                FAILED(dev->CreateShaderResourceView(t.Get(), nullptr, &bigSrv)))
                return false;
            d.Format = DXGI_FORMAT_R32_TYPELESS;
            d.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
            D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
            dv.Format = DXGI_FORMAT_D32_FLOAT;
            dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = DXGI_FORMAT_R32_FLOAT;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &z)) || FAILED(dev->CreateDepthStencilView(z.Get(), &dv, &dsv)) ||
                FAILED(dev->CreateShaderResourceView(z.Get(), &sv, &depthSrv)))
                return false;
            W = newW;
            H = newH;
        }
        if (neww != w || newh != h) {
            w = h = 0;
            outTex.Reset(); outRtv.Reset(); staging.Reset();
            D3D11_TEXTURE2D_DESC d{UINT(neww), UINT(newh), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET, 0, 0};
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &outTex)) || FAILED(dev->CreateRenderTargetView(outTex.Get(), nullptr, &outRtv)))
                return false;
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &staging))) return false;
            w = neww;
            h = newh;
        }
        return true;
    }

    bool put(ID3D11Buffer* b, const void* data, size_t n) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
        std::memcpy(m.pData, data, n);
        ctx->Unmap(b, 0);
        return true;
    }

    // Waits for everything sent so far. False when the card is lost or the time is up.
    bool finish(DWORD start) {
        ctx->End(done.Get());
        ctx->Flush();
        for (;;) {
            BOOL ready = FALSE;
            HRESULT hr = ctx->GetData(done.Get(), &ready, sizeof(ready), 0);
            if (FAILED(hr)) return false;
            if (hr == S_OK && ready) return true;
            if (GetTickCount() - start > kMaxFrameMs) return false;
            Sleep(0);
        }
    }

    bool drawTris(size_t first, size_t count) {
        const uint32_t cb[4] = {uint32_t(first), 0, 0, 0};
        if (!put(drawCb.Get(), cb, sizeof(cb))) return false;
        ctx->DrawIndexed(UINT(count * 3), UINT(first * 3), 0);
        return true;
    }

    bool render(const Mesh& mesh, const ViewParams& view, const RenderOptions& opt, std::vector<uint32_t>& out) {
        if (opt.width <= 0 || opt.height <= 0) {
            out.clear();
            return true;
        }
        const DWORD start = GetTickCount();
        int ss = std::clamp(opt.supersample, 1, 4);
        while (ss > 1 && std::max(opt.width, opt.height) * ss > 8192) ss--;
        const int bw = opt.width * ss, bh = opt.height * ss;
        if (std::max(bw, bh) > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || !targets(bw, bh, opt.width, opt.height)) return false;

        const Camera c = MakeCamera(mesh, bounds, view, bw, bh);
        FrameData f{};
        Set(f.right, c.right);
        Set(f.up, c.up);
        Set(f.eye, c.eye);
        Set(f.center, c.center);
        f.sx = 2 * c.scale / bw;
        f.sy = 2 * c.scale / bh;
        f.ox = 2 * (c.cx - c.ox * c.scale) / bw - 1;
        f.oy = 1 - 2 * (c.cy + c.oy * c.scale) / bh;
        f.dz = 0.49f / radius;
        f.crease = 2.8f / c.scale * f.dz;
        f.defColor = opt.defaultColor;
        f.hasColor = colorSrv != nullptr;
        f.size[0] = bw;
        f.size[1] = bh;
        f.ss = ss;
        f.outlines = opt.outlines;
        f.scale2 = c.scale * c.scale;
        f.hasPictures = texelsSrv != nullptr;
        if (!put(frameCb.Get(), &f, sizeof(f))) return false;

        ID3D11ShaderResourceView* none[5] = {};
        ID3D11Buffer* cbs[2] = {frameCb.Get(), drawCb.Get()};
        const float clear[4] = {};
        const UINT stride = 12, offset = 0;
        D3D11_VIEWPORT vp{0, 0, float(bw), float(bh), 0, 1};
        ctx->PSSetShaderResources(0, 5, none);
        ctx->ClearRenderTargetView(bigRtv.Get(), clear);
        ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0, 0);
        ctx->OMSetRenderTargets(1, bigRtv.GetAddressOf(), dsv.Get());
        ctx->OMSetDepthStencilState(depthOn.Get(), 0);
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(raster.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(layout.Get());
        ctx->IASetVertexBuffers(0, 1, verts.GetAddressOf(), &stride, &offset);
        ctx->IASetIndexBuffer(index.Get(), DXGI_FORMAT_R32_UINT, 0);
        ctx->VSSetShader(meshVs.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, cbs);
        ctx->PSSetShader(meshPs.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 2, cbs);
        ID3D11ShaderResourceView* mesh3[3] = {vertsSrv.Get(), indexSrv.Get(), colorSrv.Get()};
        ID3D11ShaderResourceView* pictures4[4] = {uvSrv.Get(), triMatSrv.Get(), matsSrv.Get(), texelsSrv.Get()};
        ctx->PSSetShaderResources(0, 3, mesh3);
        ctx->PSSetShaderResources(5, 4, pictures4);
        ctx->VSSetShaderResources(5, 1, pictures4);

        const double most = texelsSrv ? kBatchPixels / kPictureCost : kBatchPixels;
        const double perArea = double(c.scale) * c.scale, screen = double(bw) * bh;
        size_t first = 0;
        double pixels = 0;
        int batches = 0;
        for (size_t b = 0; b < blockArea.size(); b++) {
            pixels += std::min(blockArea[b] * perArea, screen * kBlock);
            const size_t end = std::min(tris, (b + 1) * kBlock);
            const bool last = b + 1 == blockArea.size();
            if (!last && pixels < most && end - first < kBatchTris) continue;
            if (!drawTris(first, end - first)) return false;
            first = end;
            pixels = 0;
            if (last) break;
            ctx->Flush();
            if (++batches % 8 == 0 && !finish(start)) return false;
        }

        vp.Width = float(opt.width);
        vp.Height = float(opt.height);
        ctx->OMSetRenderTargets(1, outRtv.GetAddressOf(), nullptr);
        ctx->OMSetDepthStencilState(depthOff.Get(), 0);
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(fullVs.Get(), nullptr, 0);
        ctx->PSSetShader(filterPs.Get(), nullptr, 0);
        ID3D11ShaderResourceView* pics[2] = {bigSrv.Get(), depthSrv.Get()};
        ctx->PSSetShaderResources(3, 2, pics);
        ctx->Draw(3, 0);
        ctx->CopyResource(staging.Get(), outTex.Get());
        if (!finish(start)) return false;

        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        out.resize(size_t(opt.width) * opt.height);
        for (int y = 0; y < opt.height; y++)
            std::memcpy(&out[size_t(y) * opt.width], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(opt.width) * 4);
        ctx->Unmap(staging.Get(), 0);
        return dev->GetDeviceRemovedReason() == S_OK;
    }
};

GpuRenderer::GpuRenderer(std::unique_ptr<Impl> i) : impl_(std::move(i)) {}
GpuRenderer::~GpuRenderer() = default;

std::unique_ptr<GpuRenderer> GpuRenderer::Create(const Mesh& mesh, const Bounds& bounds, bool allowSoftware) {
    auto i = std::make_unique<Impl>();
    if (!i->init(mesh, bounds, allowSoftware)) return nullptr;
    return std::unique_ptr<GpuRenderer>(new GpuRenderer(std::move(i)));
}

bool GpuRenderer::Render(const Mesh& mesh, const ViewParams& view, const RenderOptions& opt, std::vector<uint32_t>& out) {
    return impl_->render(mesh, view, opt, out);
}
