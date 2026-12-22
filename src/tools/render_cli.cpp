// modelrender: renders a model file to PNG exactly as the thumbnail provider would.
// Usage: modelrender <model> <out.png> [size] [yawDeg pitchDeg]
//        modelrender --compare <model> [outPrefix]
// The second draws the model with both the CPU and the GPU renderer from several angles, and fails
// if the pictures differ noticeably. It also times both, turning the model at preview pane size.
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>

#include "../core/render.h"
#include "../gpu/gpu.h"
#include "../shell/common.h"

HINSTANCE g_hInst = nullptr;
std::atomic<long> g_dllRefs{0};

using Microsoft::WRL::ComPtr;

static bool SavePng(const wchar_t* path, int w, int h, const std::vector<uint32_t>& px) {
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> s;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) ||
        FAILED(f->CreateStream(&s)) || FAILED(s->InitializeFromFilename(path, GENERIC_WRITE)) ||
        FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(s.Get(), WICBitmapEncoderNoCache)) || FAILED(enc->CreateNewFrame(&frame, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(UINT(w), UINT(h))))
        return false;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(f->CreateBitmapFromMemory(UINT(w), UINT(h), GUID_WICPixelFormat32bppPBGRA, UINT(w * 4),
                                         UINT(px.size() * 4), (BYTE*)px.data(), &bmp)))
        return false;
    return SUCCEEDED(frame->WriteSource(bmp.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(enc->Commit());
}

static int Compare(const LoadedModel& m, const wchar_t* prefix) {
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); };
    const Bounds b = ComputeBounds(m.mesh);
    auto t = Clock::now();
    auto gpu = GpuRenderer::Create(m.mesh, b, true);
    if (!gpu) {
        printf("no gpu renderer for this model\n");
        return 3;
    }
    const double setup = ms(t);
    std::vector<uint32_t> a, g;
    RenderOptions opt;
    opt.width = 640;
    opt.height = 720;
    int bad = 0;
    const ViewParams views[] = {{}, {-0.9f, 0.52f, 1.6f, 0.f, 0.f, false}, {2.1f, -0.7f, 1.f, 0.1f, -0.05f, false}, {0.4f, 1.5f, 6.f, 0.f, 0.f, false}};
    for (int v = 0; v < 4; v++) {
        opt.supersample = v == 2 ? 1 : 2;
        RenderMesh(m.mesh, b, views[v], opt, a);
        if (!gpu->Render(m.mesh, views[v], opt, g)) {
            printf("gpu renderer gave up\n");
            return 4;
        }
        size_t off = 0, drawn = 0;
        double sum = 0;
        for (size_t i = 0; i < a.size(); i++) {
            int worst = 0;
            for (int s = 0; s < 32; s += 8) worst = std::max(worst, std::abs(int(a[i] >> s & 255) - int(g[i] >> s & 255)));
            drawn += (a[i] | g[i]) != 0;
            off += worst > 12;
            sum += worst;
        }
        const double share = drawn ? 100.0 * off / drawn : 0;
        printf("view %d: %.3f%% of drawn pixels differ, mean %.3f/255\n", v, share, drawn ? sum / drawn : 0);
        if (share > 2) bad++;
        if (prefix) {
            SavePng((std::wstring(prefix) + L"_cpu" + std::to_wstring(v) + L".png").c_str(), opt.width, opt.height, a);
            SavePng((std::wstring(prefix) + L"_gpu" + std::to_wstring(v) + L".png").c_str(), opt.width, opt.height, g);
        }
    }
    opt.supersample = 2;
    bool ok = true;
    auto spin = [&](auto&& draw) {
        ViewParams v{-0.9f, 0.52f, 1.4f, 0.f, 0.f, false};
        auto s = Clock::now();
        int n = 0;
        for (; n < 40 && (n < 3 || ms(s) < 2000); n++, v.yaw += 0.05f) draw(v);
        return ms(s) / n;
    };
    const double cpuMs = spin([&](const ViewParams& v) { RenderMesh(m.mesh, b, v, opt, a); });
    const double gpuMs = spin([&](const ViewParams& v) { ok = gpu->Render(m.mesh, v, opt, g) && ok; });
    if (!ok) {
        printf("gpu renderer gave up while turning\n");
        return 4;
    }
    printf("tris=%zu cpu=%.1fms gpu=%.1fms per frame, gpu setup=%.0fms\n", m.mesh.triCount(), cpuMs, gpuMs, setup);
    return bad ? 1 : 0;
}

int wmain(int argc, wchar_t** argv) {
    const bool compare = argc > 2 && wcscmp(argv[1], L"--compare") == 0;
    if (compare) {
        argv++;
        argc--;
    }
    if (argc < 3 && !compare) {
        fwprintf(stderr, L"usage: modelrender <model> <out.png> [size] [yawDeg pitchDeg]\n");
        return 2;
    }
    g_hInst = GetModuleHandleW(nullptr);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int size = argc > 3 ? _wtoi(argv[3]) : 256;

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        fwprintf(stderr, L"cannot open %s\n", argv[1]);
        return 1;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    auto t0 = std::chrono::steady_clock::now();
    LoadedModel m = LoadFromBytes(bytes, 120000);
    auto t1 = std::chrono::steady_clock::now();
    Bounds b = ComputeBounds(m.mesh);
    std::string pictures;
    for (const Image& im : m.mesh.images)
        pictures += (pictures.empty() ? "" : ",") + (im.levels ? std::to_string(im.w) + "x" + std::to_string(im.h) : "unreadable");
    printf("format=%s tris=%zu verts=%zu colors=%s pictures=%s load=%.0fms\n", m.format.c_str(), m.mesh.triCount(),
           m.mesh.verts.size(), m.mesh.triColor.empty() ? "no" : "yes", pictures.empty() ? "no" : pictures.c_str(),
           std::chrono::duration<double, std::milli>(t1 - t0).count());
    if (b.valid)
        printf("size=%.2f x %.2f x %.2f mm\n", b.max.x - b.min.x, b.max.y - b.min.y, b.max.z - b.min.z);

    if (compare) return m.mesh.empty() ? 1 : Compare(m, argc > 2 ? argv[2] : nullptr);
    std::vector<uint32_t> px;
    int w = size, h = size;
    if (!m.mesh.empty()) {
        RenderOptions opt;
        opt.width = w;
        opt.height = h;
        opt.supersample = size <= 256 ? 3 : 2;
        ViewParams view;
        if (argc > 5) {
            view.yaw = float(_wtof(argv[4]) * 3.14159265 / 180);
            view.pitch = float(_wtof(argv[5]) * 3.14159265 / 180);
        }
        RenderMesh(m.mesh, b, view, opt, px);
        auto t2 = std::chrono::steady_clock::now();
        printf("render=%.0fms\n", std::chrono::duration<double, std::milli>(t2 - t1).count());
    } else if (!m.embeddedPng.empty()) {
        if (!DecodePngFit(m.embeddedPng, size, size, w, h, px)) return 1;
        printf("used embedded png\n");
    } else {
        printf("error: %s\n", m.error.c_str());
        return 1;
    }
    return SavePng(argv[2], w, h, px) ? 0 : 1;
}
