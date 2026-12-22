#include "textures.h"

#include <windows.h>

#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

// Limits on what a file can ask for. A picture's real size is known before any of it is decoded.
constexpr uint32_t kMaxSide = 16384;
constexpr uint64_t kMaxPixels = 8192ull * 8192;     // in one picture
constexpr uint64_t kMaxWork = 1024ull << 20;        // pixels decoded for one model, counting every JPEG pass
constexpr uint64_t kMaxTexels = 32ull << 20;        // kept for one model, smaller copies included: 128 MB
constexpr ULONGLONG kMaxMs = 8000;

struct ComScope {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

const uint8_t kPng[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

bool IsPng(const std::vector<uint8_t>& f) { return f.size() > 8 && !std::memcmp(f.data(), kPng, 8); }
bool IsJpeg(const std::vector<uint8_t>& f) { return f.size() > 3 && f[0] == 0xFF && f[1] == 0xD8 && f[2] == 0xFF; }

// A progressive JPEG goes over the whole picture once per scan, and a tiny file can hold thousands.
uint64_t Passes(const std::vector<uint8_t>& f) {
    if (!IsJpeg(f)) return 1;
    uint64_t n = 0;
    for (size_t i = 0; i + 1 < f.size(); i++) n += f[i] == 0xFF && f[i + 1] == 0xDA;
    return std::max<uint64_t>(1, n);
}

HRESULT Open(const std::vector<uint8_t>& file, ComPtr<IWICBitmapFrameDecode>& frame) {
    if (file.size() > UINT_MAX || (!IsPng(file) && !IsJpeg(file))) return E_INVALIDARG;
    ComPtr<IStream> mem;
    mem.Attach(SHCreateMemStream(file.data(), UINT(file.size())));
    if (!mem) return E_OUTOFMEMORY;
    // Named directly: asking Windows for "a PNG decoder" could pick one some other program installed.
    ComPtr<IWICBitmapDecoder> dec;
    HRESULT hr = CoCreateInstance(IsPng(file) ? CLSID_WICPngDecoder : CLSID_WICJpegDecoder, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dec));
    if (SUCCEEDED(hr)) hr = dec->Initialize(mem.Get(), WICDecodeMetadataCacheOnDemand);
    if (SUCCEEDED(hr)) hr = dec->GetFrame(0, &frame);
    return hr;
}

uint64_t WithMips(uint64_t w, uint64_t h) {
    uint64_t n = w * h;
    while (w > 1 || h > 1) {
        w = std::max<uint64_t>(1, w / 2);
        h = std::max<uint64_t>(1, h / 2);
        n += w * h;
    }
    return n;
}

void Fit(uint32_t& w, uint32_t& h, uint32_t side) {
    const uint32_t big = std::max(w, h);
    if (big <= side) return;
    w = std::max<uint32_t>(1, uint32_t(uint64_t(w) * side / big));
    h = std::max<uint32_t>(1, uint32_t(uint64_t(h) * side / big));
}

// Appends each half-size copy after the last. See-through pixels count for less, so the colour
// hidden under them doesn't bleed into the edges.
void AddMips(Image& im) {
    uint32_t w = im.w, h = im.h;
    size_t from = 0;
    im.levels = 1;
    while (w > 1 || h > 1) {
        const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        for (uint32_t y = 0; y < nh; y++)
            for (uint32_t x = 0; x < nw; x++) {
                const uint32_t x0 = x * 2, y0 = y * 2, x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
                const uint32_t p[4] = {im.px[from + size_t(y0) * w + x0], im.px[from + size_t(y0) * w + x1],
                                       im.px[from + size_t(y1) * w + x0], im.px[from + size_t(y1) * w + x1]};
                uint32_t a = 0, r = 0, g = 0, b = 0;
                for (uint32_t c : p) a += c >> 24;
                const uint32_t total = a ? a : 4;
                for (uint32_t c : p) {
                    const uint32_t k = a ? c >> 24 : 1;
                    r += (c >> 16 & 255) * k;
                    g += (c >> 8 & 255) * k;
                    b += (c & 255) * k;
                }
                auto avg = [](uint32_t sum, uint32_t n) { return (sum + n / 2) / n; };
                im.px.push_back(avg(a, 4) << 24 | avg(r, total) << 16 | avg(g, total) << 8 | avg(b, total));
            }
        from += size_t(w) * h;
        w = nw;
        h = nh;
        im.levels++;
    }
}

bool Decode(IWICImagingFactory* f, Image& im, ULONGLONG deadline) {
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (GetTickCount64() > deadline || FAILED(Open(im.file, frame)) || FAILED(f->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)))
        return false;
    ComPtr<IWICBitmapSource> src = conv;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h))) return false;
    if (w != im.w || h != im.h) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(f->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(conv.Get(), im.w, im.h, WICBitmapInterpolationModeFant)))
            return false;
        src = scaler;
    }
    im.px.reserve(size_t(WithMips(im.w, im.h)));
    im.px.resize(size_t(im.w) * im.h);
    for (uint32_t y = 0; y < im.h; y += 256) {  // in strips, to keep an eye on the clock
        const uint32_t rows = std::min(256u, im.h - y);
        const WICRect r{0, INT(y), INT(im.w), INT(rows)};
        if (GetTickCount64() > deadline ||
            FAILED(src->CopyPixels(&r, im.w * 4, im.w * 4 * rows, reinterpret_cast<BYTE*>(&im.px[size_t(y) * im.w]))))
            return false;
    }
    AddMips(im);
    return true;
}

void DecodeAll(std::vector<Image>& images) {
    ComScope com;
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return;

    uint64_t work = 0;
    std::vector<Image*> todo;
    for (Image& im : images) {
        ComPtr<IWICBitmapFrameDecode> frame;
        UINT w = 0, h = 0;
        if (FAILED(Open(im.file, frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h || w > kMaxSide || h > kMaxSide ||
            uint64_t(w) * h > kMaxPixels)
            continue;
        const uint64_t cost = uint64_t(w) * h * Passes(im.file);
        if (cost > kMaxWork - work) continue;
        work += cost;
        im.w = w;
        im.h = h;
        todo.push_back(&im);
    }
    // The largest size at which they all fit in the memory allowed.
    for (uint32_t side = 4096;; side /= 2) {
        uint64_t total = 0;
        for (const Image* im : todo) {
            uint32_t w = im->w, h = im->h;
            Fit(w, h, side);
            total += WithMips(w, h);
        }
        if (total > kMaxTexels && side > 1) continue;
        for (Image* im : todo) Fit(im->w, im->h, side);
        break;
    }

    const ULONGLONG deadline = GetTickCount64() + kMaxMs;
    std::atomic<size_t> next{0};
    auto run = [&] {
        ComScope mine;
        for (size_t i; (i = next++) < todo.size();) {
            bool ok = false;
            try {
                ok = Decode(f.Get(), *todo[i], deadline);
            } catch (...) {  // out of memory: this one stays a flat colour
            }
            if (!ok) todo[i]->px = {};
        }
    };
    std::vector<std::thread> pool;
    try {
        for (size_t t = 1; t < std::min<size_t>({todo.size(), 4, std::max(1u, std::thread::hardware_concurrency())}); t++)
            pool.emplace_back(run);
    } catch (...) {  // no more threads: this one does the rest
    }
    run();
    for (auto& t : pool) t.join();
}

}  // namespace

void DecodeTextures(Mesh& m) {
    if (m.images.empty()) return;
    try {
        DecodeAll(m.images);
    } catch (...) {
    }
    bool any = false;
    for (Image& im : m.images) {
        im.file = {};
        if (im.px.empty()) im.w = im.h = im.levels = 0;
        any |= im.levels != 0;
    }
    if (any) {
        for (uint32_t& t : m.triMat)
            if (t && !m.images[m.materials[t - 1].image].levels) t = 0;
    } else {
        m.dropTextures();
    }
}
