// previewhost: exercises the installed handlers the way Explorer does, and saves what they draw.
//   previewhost <model> <outPrefix> [width height]
//   previewhost --dll <ModelPreview.dll> <model> <outPrefix> [width height [ms]]
//   previewhost --local <outPrefix> <model>...
// With --local each model in turn goes through Windows' preview host (prevhost.exe), started the way
// other file managers start it, and the host's integrity level is printed: 0x1000 is sandboxed.
// With --dll the pane comes straight from that file, with nothing registered, and there is no
// thumbnail. To try the pane inside the sandbox Explorer uses, run a copy marked low integrity:
//   icacls previewhost-low.exe /setintegritylevel low
// Writes <outPrefix>_pane.png (preview pane after loading), <outPrefix>_drag.png (after a
// simulated rotate-drag) and <outPrefix>_thumb.png (through the shell's thumbnail API).
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

static bool SaveHbitmap(HBITMAP bmp, const std::wstring& path) {
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    ComPtr<IWICBitmap> wb;
    if (FAILED(f->CreateBitmapFromHBITMAP(bmp, nullptr, WICBitmapUsePremultipliedAlpha, &wb))) return false;
    ComPtr<IWICStream> s;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    UINT w, h;
    wb->GetSize(&w, &h);
    return SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
           SUCCEEDED(enc->Initialize(s.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
           SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h)) &&
           SUCCEEDED(frame->WriteSource(wb.Get(), nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
}

static void Pump(DWORD ms) {
    DWORD end = GetTickCount() + ms;
    while (GetTickCount() < end) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(10);
    }
}

static bool Capture(HWND w, const std::wstring& path) {
    RECT rc;
    GetClientRect(w, &rc);
    HDC dc = GetDC(w);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    PrintWindow(w, mem, PW_CLIENTONLY);
    SelectObject(mem, old);
    bool ok = SaveHbitmap(bmp, path);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(w, dc);
    return ok;
}

// This process's integrity level, e.g. 0x1000 low, 0x2000 medium, 0x3000 high.
static DWORD Integrity(HANDLE process = GetCurrentProcess()) {
    HANDLE t = nullptr;
    BYTE buf[128];
    DWORD n = 0, rid = 0;
    if (!OpenProcessToken(process, TOKEN_QUERY, &t)) return 0;
    if (GetTokenInformation(t, TokenIntegrityLevel, buf, sizeof(buf), &n)) {
        PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
        rid = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    }
    CloseHandle(t);
    return rid;
}

static HRESULT CreateFromDll(const wchar_t* dll, const CLSID& clsid, IPreviewHandler** out) {
    HMODULE m = LoadLibraryW(dll);
    if (!m) return HRESULT_FROM_WIN32(GetLastError());
    auto get = reinterpret_cast<HRESULT(WINAPI*)(REFCLSID, REFIID, void**)>(GetProcAddress(m, "DllGetClassObject"));
    if (!get) return E_FAIL;
    ComPtr<IClassFactory> f;
    HRESULT hr = get(clsid, IID_PPV_ARGS(&f));
    return FAILED(hr) ? hr : f->CreateInstance(nullptr, IID_PPV_ARGS(out));
}

static int RunLocal(const std::wstring& prefix, int count, wchar_t** files) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PreviewHostLocal";
    RegisterClassW(&wc);
    HWND host = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP | WS_CLIPCHILDREN, 40,
                                40, 520, 600, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    int bad = 0;
    for (int i = 0; i < count; i++) {
        wchar_t id[64] = L"";
        DWORD n = ARRAYSIZE(id), pid = 0;
        AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR, ASSOCSTR_SHELLEXTENSION, PathFindExtensionW(files[i]),
                          L"{8895b1c6-b41f-4c1c-a562-0d564250836f}", id, &n);
        CLSID clsid{};
        CLSIDFromString(id, &clsid);
        ComPtr<IPreviewHandler> ph;
        ComPtr<IInitializeWithStream> init;
        ComPtr<IStream> stream;
        RECT rc{0, 0, 520, 600};
        HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&ph)), hrInit = E_FAIL, hrShow = E_FAIL;
        if (SUCCEEDED(hr)) hr = ph.As(&init);
        if (SUCCEEDED(hr)) hr = SHCreateStreamOnFileEx(files[i], STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr, &stream);
        if (SUCCEEDED(hr)) hrInit = init->Initialize(stream.Get(), STGM_READ);
        if (SUCCEEDED(hrInit)) {
            ph->SetWindow(host, &rc);
            hrShow = ph->DoPreview();
        }
        Pump(2500);
        HWND pane = GetWindow(host, GW_CHILD);
        DWORD level = 0;
        if (pane) {
            GetWindowThreadProcessId(pane, &pid);
            if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                level = Integrity(p);
                CloseHandle(p);
            }
            Capture(pane, prefix + std::to_wstring(i) + L".png");
        }
        wprintf(L"%s: create=0x%08lx init=0x%08lx show=0x%08lx host pid %lu integrity 0x%lx\n", PathFindFileNameW(files[i]), hr,
                hrInit, hrShow, pid, level);
        if (FAILED(hrShow) || !pane) bad++;
        if (ph) ph->Unload();
    }
    DestroyWindow(host);
    return bad;
}

int wmain(int argc, wchar_t** argv) {
    if (argc > 3 && wcscmp(argv[1], L"--local") == 0) {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        return RunLocal(argv[2], argc - 3, argv + 3);
    }
    const wchar_t* dll = nullptr;
    if (argc > 2 && wcscmp(argv[1], L"--dll") == 0) {
        dll = argv[2];
        argv += 2;
        argc -= 2;
    }
    if (argc < 3) {
        fwprintf(stderr, L"usage: previewhost <model> <outPrefix> [width height]\n");
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring file = argv[1], prefix = argv[2];
    int W = argc > 4 ? _wtoi(argv[3]) : 520, H = argc > 4 ? _wtoi(argv[4]) : 600;

    const wchar_t* ext = PathFindExtensionW(file.c_str());
    wchar_t prevClsid[64] = L"", thumbClsid[64] = L"";
    DWORD n = ARRAYSIZE(prevClsid);
    AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR, ASSOCSTR_SHELLEXTENSION, ext,
                      L"{8895b1c6-b41f-4c1c-a562-0d564250836f}", prevClsid, &n);
    n = ARRAYSIZE(thumbClsid);
    AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR, ASSOCSTR_SHELLEXTENSION, ext,
                      L"{e357fccd-a995-4576-b01f-234630154e96}", thumbClsid, &n);
    if (dll) wcscpy_s(prevClsid, L"{0C0921B3-F9B2-484C-9A65-4B2A03153517}");
    wprintf(L"integrity level 0x%lx\n", Integrity());
    wprintf(L"%s preview handler: %s\n%s thumbnail provider: %s\n", ext, prevClsid, ext, thumbClsid);

    // Thumbnail through the shell, as Explorer asks for it.
    if (!dll) {
        ComPtr<IShellItemImageFactory> fac;
        HBITMAP bmp = nullptr;
        HRESULT hr = SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(&fac));
        if (SUCCEEDED(hr)) hr = fac->GetImage({256, 256}, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bmp);
        wprintf(L"thumbnail: hr=0x%08lx\n", hr);
        if (bmp) {
            SaveHbitmap(bmp, prefix + L"_thumb.png");
            DeleteObject(bmp);
        }
    }

    CLSID clsid;
    if (FAILED(CLSIDFromString(prevClsid, &clsid))) return 1;
    ComPtr<IPreviewHandler> ph;
    HRESULT hr = dll ? CreateFromDll(dll, clsid, &ph)
                     : CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ph));
    wprintf(L"create preview handler: hr=0x%08lx\n", hr);
    if (FAILED(hr)) return 1;
    ComPtr<IInitializeWithStream> init;
    ComPtr<IStream> stream;
    if (FAILED(ph.As(&init)) ||
        FAILED(SHCreateStreamOnFileEx(file.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr, &stream)) ||
        FAILED(init->Initialize(stream.Get(), STGM_READ)))
        return 1;

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PreviewHostTest";
    RegisterClassW(&wc);
    HWND host = CreateWindowExW(0, wc.lpszClassName, L"preview host", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, W + 40,
                                H + 60, nullptr, nullptr, wc.hInstance, nullptr);
    RECT rc{0, 0, W, H};
    if (ComPtr<IPreviewHandlerVisuals> vis; SUCCEEDED(ph.As(&vis))) {
        vis->SetBackgroundColor(RGB(32, 32, 32));
        vis->SetTextColor(RGB(230, 230, 230));
    }
    ph->SetWindow(host, &rc);
    DWORD t0 = GetTickCount();
    hr = ph->DoPreview();
    wprintf(L"DoPreview: hr=0x%08lx (%lu ms)\n", hr, GetTickCount() - t0);
    Pump(argc > 5 ? DWORD(_wtoi(argv[5])) : 2500);
    HWND pane = GetWindow(host, GW_CHILD);
    Capture(pane, prefix + L"_pane.png");

    // Rotate-drag 120 px to the right and 40 px up.
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(200, 300));
    for (int i = 1; i <= 12; i++) {
        SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(200 + i * 10, 300 - i * 3));
        UpdateWindow(pane);
    }
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(320, 264));
    SendMessageW(pane, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(300, 300));
    Pump(500);
    Capture(pane, prefix + L"_drag.png");

    ph->Unload();
    DestroyWindow(host);
    wprintf(L"done\n");
    return 0;
}
