#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <new>

#include "../core/render.h"
#include "../gpu/gpu.h"
#include "common.h"

namespace {

constexpr UINT WM_APP_LOADED = WM_APP + 1;
constexpr UINT WM_APP_GPU = WM_APP + 2;
const wchar_t kWndClass[] = L"ModelPreviewPane";

bool AppsUseDarkTheme() {
    DWORD v = 1, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size);
    return v == 0;
}

// Explorer hands preview handlers light colours even in dark mode; follow the app theme instead.
void ThemeColors(COLORREF& bg, COLORREF& fg) {
    if (!AppsUseDarkTheme()) return;
    if (GetRValue(bg) + GetGValue(bg) + GetBValue(bg) > 3 * 128) {
        bg = RGB(25, 25, 25);
        fg = RGB(225, 225, 225);
    }
}

uint32_t ToRgb(COLORREF c) { return (uint32_t(GetRValue(c)) << 16) | (uint32_t(GetGValue(c)) << 8) | GetBValue(c); }

std::wstring Widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::wstring Thousands(size_t n) {
    std::wstring s = std::to_wstring(n);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), 1, L',');
    return s;
}

// Explorer starts prevhost.exe with low integrity, but other file managers (RustyFiles, for one)
// start it with a plain CoCreateInstance, which gives it all of the user's rights. So take those
// away ourselves before looking at a file: a low-integrity process can't write to the user's files
// or settings. It can't be undone, and only applies to the preview host, never to a program that
// loaded us into itself. False = we are in the host and couldn't.
bool EnterSandbox() {
    wchar_t exe[MAX_PATH];
    const DWORD len = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    const wchar_t* name = wcsrchr(exe, L'\\');
    if (!len || len >= ARRAYSIZE(exe) || !name || _wcsicmp(name + 1, L"prevhost.exe") != 0) return true;

    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, &token)) return false;
    alignas(TOKEN_MANDATORY_LABEL) BYTE buf[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE];
    DWORD n = 0;
    bool ok = false;
    if (GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &n)) {
        PSID have = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
        ok = *GetSidSubAuthority(have, *GetSidSubAuthorityCount(have) - 1u) <= SECURITY_MANDATORY_LOW_RID;
    }
    if (!ok) {
        BYTE sid[SECURITY_MAX_SID_SIZE];
        DWORD size = sizeof(sid);
        TOKEN_MANDATORY_LABEL low{};
        low.Label.Attributes = SE_GROUP_INTEGRITY;
        low.Label.Sid = sid;
        ok = CreateWellKnownSid(WinLowLabelSid, nullptr, sid, &size) &&
             SetTokenInformation(token, TokenIntegrityLevel, &low, sizeof(low) + size);
    }
    CloseHandle(token);
    return ok;
}

// Shared between the pane and its loader thread, so either can go away first.
struct LoadJob {
    std::vector<uint8_t> bytes;
    std::shared_ptr<LoadedModel> result = std::make_shared<LoadedModel>();  // read-only once done
    std::atomic<bool> done{false};
    std::unique_ptr<GpuRenderer> gpu;  // null: keep drawing with the CPU
    std::atomic<bool> gpuDone{false};
};

DWORD WINAPI LoaderThread(void* arg) {
    auto* holder = static_cast<std::pair<std::shared_ptr<LoadJob>, HWND>*>(arg);
    {
        std::shared_ptr<LoadJob> job = holder->first;
        HWND hwnd = holder->second;
        delete holder;
        *job->result = LoadFromBytes(job->bytes, 120000);
        job->bytes = {};
        job->done = true;
        PostMessageW(hwnd, WM_APP_LOADED, 0, 0);
        // Starting Direct3D takes longer than reading a small model, so the pane draws with the CPU
        // until this is ready.
        try {
            const Mesh& mesh = job->result->mesh;
            if (!mesh.empty()) job->gpu = GpuRenderer::Create(mesh, ComputeBounds(mesh));
        } catch (...) {  // out of memory: the CPU renderer needs less
        }
        job->gpuDone = true;
        PostMessageW(hwnd, WM_APP_GPU, 0, 0);
    }
    // We pinned the DLL when starting the thread; unpin it on the way out.
    FreeLibraryAndExitThread(g_hInst, 0);
}

// Explorer is per-monitor DPI aware, but the preview host process (prevhost.exe) that loads
// us may not be. With two screens at different scaling, a rect handed over from Explorer is in
// Explorer's pixels while our window would be placed in the host's scaled pixels, so the view
// lands shifted and the wrong size. Create and move our window as per-monitor aware, and size
// it from the parent's client area measured in that same mode.
struct PerMonitorDpiScope {
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~PerMonitorDpiScope() {
        if (old) SetThreadDpiAwarenessContext(old);
    }
};

RECT FillParent(HWND parent, const RECT& given) {
    RECT pc{};
    if (parent && GetClientRect(parent, &pc) && pc.right > 0 && pc.bottom > 0) return pc;
    return given;
}

class PreviewPane {
public:
    PreviewPane(HWND parent, const RECT& rc, std::vector<uint8_t>&& bytes, COLORREF bg, COLORREF fg, const LOGFONTW* lf)
        : bg_(bg), fg_(fg) {
        ThemeColors(bg_, fg_);
        if (lf) font_ = CreateFontIndirectW(lf);
        if (!font_) {
            NONCLIENTMETRICSW ncm{sizeof(ncm)};
            SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
            font_ = CreateFontIndirectW(&ncm.lfMessageFont);
        }
        {
            PerMonitorDpiScope dpi;
            RECT r = FillParent(parent, rc);
            hwnd_ = CreateWindowExW(0, kWndClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, r.left, r.top,
                                    r.right - r.left, r.bottom - r.top, parent, nullptr, g_hInst, this);
        }

        job_ = std::make_shared<LoadJob>();
        job_->bytes = std::move(bytes);
        HMODULE pin = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&LoaderThread), &pin);
        auto* arg = new std::pair<std::shared_ptr<LoadJob>, HWND>(job_, hwnd_);
        HANDLE th = CreateThread(nullptr, 0, LoaderThread, arg, 0, nullptr);
        if (th) {
            CloseHandle(th);
        } else {
            delete arg;
            FreeLibrary(pin);
            error_ = L"Could not start loading.";
            loading_ = false;
        }
    }

    ~PreviewPane() {
        if (hwnd_) {
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            DestroyWindow(hwnd_);
        }
        if (font_) DeleteObject(font_);
    }

    HWND hwnd() const { return hwnd_; }
    void setRect(const RECT& rc) {
        PerMonitorDpiScope dpi;
        RECT r = FillParent(GetParent(hwnd_), rc);
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    void setParent(HWND parent) {
        PerMonitorDpiScope dpi;
        SetParent(hwnd_, parent);
    }
    void setColors(COLORREF bg, COLORREF fg) {
        bg_ = bg;
        fg_ = fg;
        ThemeColors(bg_, fg_);
        pngPx_.clear();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void setFont(const LOGFONTW* lf) {
        if (HFONT f = CreateFontIndirectW(lf)) {
            if (font_) DeleteObject(font_);
            font_ = f;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto self = reinterpret_cast<PreviewPane*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self) {
            self->hwnd_ = h;
            LRESULT r;
            if (self->handle(msg, wp, lp, r)) return r;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

private:
    enum class Drag { None, Rotate, Pan };

    bool handle(UINT msg, WPARAM wp, LPARAM lp, LRESULT& r) {
        r = 0;
        switch (msg) {
            case WM_ERASEBKGND:
                r = 1;
                return true;
            case WM_PAINT:
                paint();
                return true;
            case WM_SIZE:
                if (!moved_) fitted_ = false;  // refit to the new size until the person moves the view
                InvalidateRect(hwnd_, nullptr, FALSE);
                return true;
            case WM_APP_GPU:
                if (job_ && job_->gpuDone && !loading_) {
                    gpu_ = std::move(job_->gpu);
                    job_.reset();
                    lastFastMs_ = 0;
                    DebugLog("gpu renderer: %s", gpu_ ? "ready" : "not used");
                    if (gpu_) InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return true;
            case WM_APP_LOADED:
                if (job_ && job_->done && loading_) {
                    model_ = job_->result;
                    loading_ = false;
                    bounds_ = ComputeBounds(model_->mesh);
                    DebugLog("loaded %s tris=%zu err=%s", model_->format.c_str(), model_->mesh.triCount(),
                             model_->error.c_str());
                    if (model_->mesh.empty() && model_->embeddedPng.empty()) error_ = Widen(model_->error);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return true;
            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN:
                if (model_->mesh.empty()) return false;
                drag_ = (msg == WM_LBUTTONDOWN && !(wp & MK_SHIFT)) ? Drag::Rotate : Drag::Pan;
                moved_ = true;
                last_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                SetCapture(hwnd_);
                return true;
            case WM_MOUSEMOVE:
                if (drag_ != Drag::None) {
                    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                    float dx = float(p.x - last_.x), dy = float(p.y - last_.y);
                    last_ = p;
                    if (drag_ == Drag::Rotate) {
                        view_.yaw -= dx * 0.01f;
                        view_.pitch = std::fmax(-1.55f, std::fmin(1.55f, view_.pitch + dy * 0.01f));
                    } else {
                        RECT rc;
                        GetClientRect(hwnd_, &rc);
                        float m = float(std::max<LONG>(1, std::min(rc.right, rc.bottom)));
                        view_.panX += dx / m;
                        view_.panY += dy / m;
                    }
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return true;
            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
            case WM_MBUTTONUP:
                if (drag_ != Drag::None) {
                    drag_ = Drag::None;
                    ReleaseCapture();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return true;
                }
                return msg == WM_RBUTTONUP;  // no context menu over the model
            case WM_CAPTURECHANGED:
                if (drag_ != Drag::None) {
                    drag_ = Drag::None;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return true;
            case WM_MOUSEWHEEL: {
                float steps = float(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
                moved_ = true;
                view_.zoom = std::fmax(0.05f, std::fmin(50.f, view_.zoom * std::pow(1.15f, steps)));
                InvalidateRect(hwnd_, nullptr, FALSE);
                return true;
            }
            case WM_LBUTTONDBLCLK:
                resetView();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return true;
        }
        return false;
    }

    void resetView() {
        view_ = ViewParams{};
        view_.tightFit = false;
        fitted_ = false;
        moved_ = false;
    }

    void paint() {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd_, &ps);
        RECT rc;
        GetClientRect(hwnd_, &rc);
        const int w = rc.right, h = rc.bottom;
        DebugLog("paint %dx%d loading=%d visible=%d", w, h, int(loading_), int(IsWindowVisible(hwnd_)));
        if (w > 0 && h > 0) {
            BITMAPINFO bi{};
            bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
            void* bits = nullptr;
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (mem && dib && bits) {
                HGDIOBJ oldBmp = SelectObject(mem, dib);
                draw(mem, static_cast<uint32_t*>(bits), w, h);
                BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
                SelectObject(mem, oldBmp);
            }
            if (dib) DeleteObject(dib);
            if (mem) DeleteDC(mem);
        }
        EndPaint(hwnd_, &ps);
    }

    void draw(HDC mem, uint32_t* bits, int w, int h) {
        const uint32_t bg = ToRgb(bg_);
        std::fill(bits, bits + size_t(w) * h, 0xFF000000u | bg);
        HGDIOBJ oldFont = SelectObject(mem, font_);
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, fg_);

        if (loading_) {
            RECT r{0, 0, w, h};
            DrawTextW(mem, L"Loading model…", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (!model_->mesh.empty()) {
            if (!fitted_) {
                view_.tightFit = false;
                view_.zoom = FitZoom(model_->mesh, bounds_, view_, w, h - 2 * lineHeight(mem));
                fitted_ = true;
            }
            const bool fast = drag_ != Drag::None;
            const int div = (fast && !gpu_ && lastFastMs_ > 45) ? 2 : 1;
            RenderOptions opt;
            opt.width = w / div;
            opt.height = h / div;
            opt.supersample = gpu_ ? (fast && lastFastMs_ > 45 ? 1 : 2) : fast ? 1 : (model_->mesh.triCount() > 4'000'000 ? 1 : 2);
            auto t0 = std::chrono::steady_clock::now();
            if (gpu_ && !gpu_->Render(model_->mesh, view_, opt, frame_)) {
                DebugLog("gpu renderer gave up");
                gpu_.reset();
            }
            if (!gpu_) RenderMesh(model_->mesh, bounds_, view_, opt, frame_);
            CompositeOver(frame_, bg);
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (fast && div == 1) lastFastMs_ = ms;
            if (div == 1) {
                std::copy(frame_.begin(), frame_.end(), bits);
            } else {
                BITMAPINFO bi{};
                bi.bmiHeader = {sizeof(BITMAPINFOHEADER), opt.width, -opt.height, 1, 32, BI_RGB};
                SetStretchBltMode(mem, HALFTONE);
                StretchDIBits(mem, 0, 0, w, h, 0, 0, opt.width, opt.height, frame_.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
            }
            drawInfo(mem, w, h);
        } else if (!model_->embeddedPng.empty()) {
            if (pngPx_.empty() || pngFor_.cx != w || pngFor_.cy != h) {
                pngFor_ = {w, h};
                if (!DecodePngFit(model_->embeddedPng, w, h - 2 * lineHeight(mem), pngW_, pngH_, pngPx_)) pngPx_.clear();
                CompositeOver(pngPx_, bg);
            }
            if (!pngPx_.empty()) {
                int ox = (w - pngW_) / 2, oy = (h - pngH_) / 2;
                for (int y = 0; y < pngH_; y++)
                    if (oy + y >= 0 && oy + y < h)
                        std::copy(&pngPx_[size_t(y) * pngW_], &pngPx_[size_t(y) * pngW_] + pngW_,
                                  bits + size_t(oy + y) * w + std::max(0, ox));
            }
            RECT r{8, h - lineHeight(mem) - 6, w - 8, h - 4};
            DrawTextW(mem, L"Slicer preview image (no model geometry in this file)", -1, &r,
                      DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        } else {
            RECT r{16, 0, w - 16, h};
            std::wstring msg = error_.empty() ? L"Nothing to show." : error_;
            RECT calc = r;
            DrawTextW(mem, msg.c_str(), -1, &calc, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
            r.top = (h - (calc.bottom - calc.top)) / 2;
            DrawTextW(mem, msg.c_str(), -1, &r, DT_CENTER | DT_WORDBREAK);
        }
        SelectObject(mem, oldFont);
    }

    int lineHeight(HDC dc) {
        TEXTMETRICW tm{};
        GetTextMetricsW(dc, &tm);
        return tm.tmHeight;
    }

    void drawInfo(HDC mem, int w, int h) {
        V3 s{bounds_.max.x - bounds_.min.x, bounds_.max.y - bounds_.min.y, bounds_.max.z - bounds_.min.z};
        wchar_t dims[256];
        _snwprintf_s(dims, _TRUNCATE, L"%.1f × %.1f × %.1f mm   ·   %s triangles   ·   %hs", s.x, s.y, s.z,
                   Thousands(model_->mesh.triCount()).c_str(),
                   (model_->format + (model_->note.empty() ? "" : ", " + model_->note)).c_str());
        int lh = lineHeight(mem);
        RECT r{8, h - lh - 6, w - 8, h - 4};
        DrawTextW(mem, dims, -1, &r, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (w > 360) {
            // Hint in a colour halfway between text and background.
            COLORREF mid = RGB((GetRValue(fg_) + GetRValue(bg_)) / 2, (GetGValue(fg_) + GetGValue(bg_)) / 2,
                               (GetBValue(fg_) + GetBValue(bg_)) / 2);
            SetTextColor(mem, mid);
            RECT t{8, 6, w - 8, 6 + lh};
            DrawTextW(mem, L"Drag to rotate · right-drag to pan · scroll to zoom · double-click to reset", -1,
                      &t, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            SetTextColor(mem, fg_);
        }
    }

    HWND hwnd_ = nullptr;
    COLORREF bg_, fg_;
    HFONT font_ = nullptr;
    std::shared_ptr<LoadJob> job_;
    bool loading_ = true;
    std::shared_ptr<const LoadedModel> model_ = std::make_shared<LoadedModel>();
    std::unique_ptr<GpuRenderer> gpu_;
    Bounds bounds_;
    std::wstring error_;
    ViewParams view_{-0.9f, 0.52f, 1.f, 0.f, 0.f, false};
    bool fitted_ = false;
    bool moved_ = false;  // the person has rotated, panned or zoomed
    Drag drag_ = Drag::None;
    POINT last_{};
    double lastFastMs_ = 0;
    std::vector<uint32_t> frame_;
    std::vector<uint32_t> pngPx_;
    int pngW_ = 0, pngH_ = 0;
    SIZE pngFor_{};
};

void RegisterPaneClass() {
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = PreviewPane::WndProc;
        wc.hInstance = g_hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
        wc.lpszClassName = kWndClass;
        RegisterClassExW(&wc);
    });
}

class PreviewHandler final : public IPreviewHandler,
                             public IPreviewHandlerVisuals,
                             public IInitializeWithStream,
                             public IObjectWithSite,
                             public IOleWindow {
public:
    PreviewHandler() { DllAddRef(); }
    ~PreviewHandler() {
        Unload();
        if (site_) site_->Release();
        DllRelease();
    }

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IPreviewHandler) *ppv = static_cast<IPreviewHandler*>(this);
        else if (riid == IID_IPreviewHandlerVisuals) *ppv = static_cast<IPreviewHandlerVisuals*>(this);
        else if (riid == IID_IInitializeWithStream) *ppv = static_cast<IInitializeWithStream*>(this);
        else if (riid == IID_IObjectWithSite) *ppv = static_cast<IObjectWithSite*>(this);
        else if (riid == IID_IOleWindow) *ppv = static_cast<IOleWindow*>(this);
        else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }

    // IInitializeWithStream
    IFACEMETHODIMP Initialize(IStream* s, DWORD) override {
        DebugLog("preview Initialize stream=%p", s);
        if (!s) return E_INVALIDARG;
        if (stream_) stream_->Release();
        stream_ = s;
        stream_->AddRef();
        return S_OK;
    }

    // IObjectWithSite
    IFACEMETHODIMP SetSite(IUnknown* site) override {
        if (site_) site_->Release();
        site_ = site;
        if (site_) site_->AddRef();
        return S_OK;
    }
    IFACEMETHODIMP GetSite(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        return site_ ? site_->QueryInterface(riid, ppv) : E_FAIL;
    }

    // IOleWindow
    IFACEMETHODIMP GetWindow(HWND* phwnd) override {
        if (!phwnd) return E_INVALIDARG;
        *phwnd = parent_;
        return S_OK;
    }
    IFACEMETHODIMP ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }

    // IPreviewHandler
    IFACEMETHODIMP SetWindow(HWND hwnd, const RECT* rc) override {
        DebugLog("SetWindow hwnd=%p rect=%ld,%ld,%ld,%ld", hwnd, rc ? rc->left : 0, rc ? rc->top : 0,
                 rc ? rc->right : 0, rc ? rc->bottom : 0);
        if (!hwnd || !rc) return E_INVALIDARG;
        parent_ = hwnd;
        rect_ = *rc;
        if (pane_) {
            pane_->setParent(parent_);
            pane_->setRect(rect_);
        }
        return S_OK;
    }
    IFACEMETHODIMP SetRect(const RECT* rc) override {
        if (!rc) return E_INVALIDARG;
        rect_ = *rc;
        if (pane_) pane_->setRect(rect_);
        return S_OK;
    }
    IFACEMETHODIMP DoPreview() override {
        DebugLog("DoPreview pane=%p stream=%p parent=%p", pane_.get(), stream_, parent_);
        if (pane_ || !stream_ || !parent_) return E_FAIL;
        if (!EnterSandbox()) return E_ACCESSDENIED;
        std::vector<uint8_t> bytes;
        HRESULT hr = ReadAll(stream_, bytes);
        DebugLog("ReadAll hr=0x%08lx bytes=%zu", hr, bytes.size());
        if (FAILED(hr)) return hr;
        RegisterPaneClass();
        pane_ = std::make_unique<PreviewPane>(parent_, rect_, std::move(bytes), bg_, fg_, haveFont_ ? &font_ : nullptr);
        DebugLog("pane hwnd=%p err=%lu", pane_->hwnd(), GetLastError());
        return pane_->hwnd() ? S_OK : E_FAIL;
    }
    IFACEMETHODIMP Unload() override {
        pane_.reset();
        if (stream_) {
            stream_->Release();
            stream_ = nullptr;
        }
        return S_OK;
    }
    IFACEMETHODIMP SetFocus() override {
        if (pane_) ::SetFocus(pane_->hwnd());
        return S_OK;
    }
    IFACEMETHODIMP QueryFocus(HWND* phwnd) override {
        if (!phwnd) return E_INVALIDARG;
        *phwnd = ::GetFocus();
        return *phwnd ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    IFACEMETHODIMP TranslateAccelerator(MSG* msg) override {
        HRESULT hr = S_FALSE;
        IPreviewHandlerFrame* frame = nullptr;
        if (site_ && SUCCEEDED(site_->QueryInterface(IID_PPV_ARGS(&frame)))) {
            hr = frame->TranslateAccelerator(msg);
            frame->Release();
        }
        return hr;
    }

    // IPreviewHandlerVisuals
    IFACEMETHODIMP SetBackgroundColor(COLORREF c) override {
        bg_ = c;
        if (pane_) pane_->setColors(bg_, fg_);
        return S_OK;
    }
    IFACEMETHODIMP SetFont(const LOGFONTW* lf) override {
        if (!lf) return E_INVALIDARG;
        font_ = *lf;
        haveFont_ = true;
        if (pane_) pane_->setFont(lf);
        return S_OK;
    }
    IFACEMETHODIMP SetTextColor(COLORREF c) override {
        fg_ = c;
        if (pane_) pane_->setColors(bg_, fg_);
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
    IStream* stream_ = nullptr;
    IUnknown* site_ = nullptr;
    HWND parent_ = nullptr;
    RECT rect_{};
    COLORREF bg_ = GetSysColor(COLOR_WINDOW);
    COLORREF fg_ = GetSysColor(COLOR_WINDOWTEXT);
    LOGFONTW font_{};
    bool haveFont_ = false;
    std::unique_ptr<PreviewPane> pane_;
};

}  // namespace

HRESULT CreatePreviewHandler(REFIID riid, void** ppv) {
    auto* p = new (std::nothrow) PreviewHandler();
    if (!p) return E_OUTOFMEMORY;
    HRESULT hr = p->QueryInterface(riid, ppv);
    p->Release();
    return hr;
}
