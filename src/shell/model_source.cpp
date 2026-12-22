#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>

#include "../core/textures.h"
#include "common.h"

using Microsoft::WRL::ComPtr;

std::wstring ModuleDir() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(g_hInst, buf, ARRAYSIZE(buf));
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

void DebugLog(const char* fmt, ...) {
    static std::wstring path = [] {
        PWSTR base = nullptr;
        std::wstring p;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppDataLow, 0, nullptr, &base))) p = base;
        CoTaskMemFree(base);
        return p.empty() ? p : p + L"\\ModelPreview\\debug.txt";
    }();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    char line[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = sprintf_s(line, "%02d:%02d:%02d.%03d pid=%lu tid=%lu ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                      GetCurrentProcessId(), GetCurrentThreadId());
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    strcat_s(line, "\n");
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"ab") == 0 && f) {
        fputs(line, f);
        fclose(f);
    }
}

HRESULT ReadAll(IStream* s, std::vector<uint8_t>& out, uint64_t maxBytes) {
    if (!s) return E_INVALIDARG;
    STATSTG st{};
    LARGE_INTEGER zero{};
    s->Seek(zero, STREAM_SEEK_SET, nullptr);
    out.clear();
    if (SUCCEEDED(s->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0) {
        if (uint64_t(st.cbSize.QuadPart) > maxBytes) return E_OUTOFMEMORY;
        try {
            out.resize(size_t(st.cbSize.QuadPart));
        } catch (...) {
            return E_OUTOFMEMORY;
        }
        size_t got = 0;
        while (got < out.size()) {
            ULONG chunk = ULONG(std::min<size_t>(out.size() - got, 64u << 20)), read = 0;
            HRESULT hr = s->Read(out.data() + got, chunk, &read);
            if (FAILED(hr)) return hr;
            if (read == 0) break;
            got += read;
        }
        out.resize(got);
        return S_OK;
    }
    // Unknown length: read until end.
    uint8_t buf[1 << 16];
    for (;;) {
        ULONG read = 0;
        HRESULT hr = s->Read(buf, sizeof(buf), &read);
        if (FAILED(hr)) return hr;
        if (read == 0) break;
        if (out.size() + read > maxBytes) return E_OUTOFMEMORY;
        out.insert(out.end(), buf, buf + read);
        if (hr == S_FALSE) break;
    }
    return S_OK;
}

// ---------------------------------------------------------------- STEP via StepMesher.exe

namespace {

uint64_t Fnv1a(const uint8_t* d, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ d[i]) * 1099511628211ull;
    return h ^ n;
}

std::wstring CacheDir() {
    // LocalLow is writable from the low-integrity preview host as well as normal processes.
    PWSTR base = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppDataLow, 0, nullptr, &base))) dir = base;
    CoTaskMemFree(base);
    if (dir.empty()) return L"";
    dir += L"\\ModelPreview";
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\cache";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

bool WriteFileAll(const std::wstring& path, const std::vector<uint8_t>& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t off = 0;
    bool ok = true;
    while (ok && off < data.size()) {
        DWORD chunk = DWORD(std::min<size_t>(data.size() - off, 64u << 20)), wrote = 0;
        ok = WriteFile(h, data.data() + off, chunk, &wrote, nullptr) && wrote == chunk;
        off += wrote;
    }
    CloseHandle(h);
    return ok;
}

// Keeps the cache under ~512 MB by deleting the least recently written meshes, and removes
// temporary STEP copies left behind for more than a day.
void PruneCache(const std::wstring& dir) {
    struct Item {
        std::wstring path;
        uint64_t size;
        uint64_t time;
    };
    std::vector<Item> items;
    uint64_t total = 0, now = 0;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    now = (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        uint64_t size = (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        uint64_t t = (uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
        const wchar_t* ext = PathFindExtensionW(fd.cFileName);
        if ((_wcsicmp(ext, L".step") == 0 || _wcsicmp(ext, L".igs") == 0) && now - t > 864000000000ull) DeleteFileW(p.c_str());
        else if (_wcsicmp(ext, L".mpm") == 0) {
            items.push_back({p, size, t});
            total += size;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    const uint64_t limit = 512ull << 20;
    if (total <= limit) return;
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.time < b.time; });
    for (auto& it : items) {
        if (total <= limit * 3 / 4) break;
        if (DeleteFileW(it.path.c_str())) total -= it.size;
    }
}

bool MeshStep(const std::vector<uint8_t>& bytes, DWORD timeoutMs, bool iges, Mesh& mesh, std::string& err) {
    const std::string kind = iges ? "IGES" : "STEP";
    std::wstring dir = CacheDir();
    if (dir.empty()) {
        err = "No cache folder for CAD meshes.";
        return false;
    }
    wchar_t name[32];
    swprintf_s(name, L"%016llx", static_cast<unsigned long long>(Fnv1a(bytes.data(), bytes.size())));
    std::wstring cached = dir + L"\\" + name + L".mpm";
    if (ReadMeshFile(cached, mesh)) return !mesh.empty();
    std::wstring failed = cached + L".failed";  // written by StepMesher when it gives up
    if (GetFileAttributesW(failed.c_str()) != INVALID_FILE_ATTRIBUTES) {
        err = "This " + kind + " file could not be meshed.";
        return false;
    }

    std::wstring exe = ModuleDir() + L"\\StepMesher.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = "StepMesher.exe is not installed, so " + kind + " files cannot be shown.";
        return false;
    }

    // If a mesher is already working on this file (say, for the thumbnail), wait for that one.
    std::wstring lock = cached + L".lock";
    HANDLE proc = nullptr;
    {
        FILE* f = nullptr;
        unsigned long pid = 0;
        if (_wfopen_s(&f, lock.c_str(), L"rb") == 0 && f) {
            if (fscanf_s(f, "%lu", &pid) != 1) pid = 0;
            fclose(f);
        }
        if (pid) {
            proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            wchar_t img[MAX_PATH];
            DWORD n = ARRAYSIZE(img);
            if (proc && (!QueryFullProcessImageNameW(proc, 0, img, &n) || !StrStrIW(img, L"StepMesher.exe") ||
                         WaitForSingleObject(proc, 0) != WAIT_TIMEOUT)) {
                CloseHandle(proc);
                proc = nullptr;
            }
        }
    }

    if (!proc) {
        wchar_t tag[32];
        swprintf_s(tag, L".%lu.%lu", GetCurrentProcessId(), GetCurrentThreadId());
        std::wstring input = dir + L"\\" + name + tag + (iges ? L".igs" : L".step");
        if (!WriteFileAll(input, bytes)) {
            err = "Could not write a temporary copy of the " + kind + " file.";
            return false;
        }
        // The mesher deletes its input when done. It is not tied to our lifetime: if we give up
        // waiting, it finishes in the background and the next preview reads the cache.
        std::wstring cmd = L"\"" + exe + L"\" \"" + input + L"\" \"" + cached + L"\" --delete-input";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        DWORD flags = CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS;
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags | CREATE_BREAKAWAY_FROM_JOB,
                            nullptr, nullptr, &si, &pi) &&
            !CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi)) {
            DeleteFileW(input.c_str());
            err = "Could not start StepMesher.exe.";
            return false;
        }
        CloseHandle(pi.hThread);
        proc = pi.hProcess;
        FILE* f = nullptr;
        if (_wfopen_s(&f, lock.c_str(), L"wb") == 0 && f) {
            fprintf(f, "%lu", pi.dwProcessId);
            fclose(f);
        }
    }

    DWORD w = WaitForSingleObject(proc, timeoutMs);
    CloseHandle(proc);
    if (w != WAIT_OBJECT_0) {
        err = "Still meshing this " + kind + " file. It will show next time you select it.";
        return false;
    }
    DeleteFileW(lock.c_str());
    PruneCache(dir);
    if (ReadMeshFile(cached, mesh) && !mesh.empty()) return true;
    err = "This " + kind + " file could not be meshed.";
    return false;
}

}  // namespace

LoadedModel LoadFromBytes(const std::vector<uint8_t>& bytes, DWORD stepTimeoutMs) {
    const FileKind kind = SniffKind(bytes.data(), bytes.size());
    if (NeedsMesher(kind)) {
        LoadedModel r;
        const bool iges = kind == FileKind::Iges;
        r.format = iges ? "IGES" : "STEP";
        try {
            if (!MeshStep(bytes, stepTimeoutMs, iges, r.mesh, r.error)) r.mesh = Mesh{};
        } catch (...) {
            r.mesh = Mesh{};
            r.error = "The model is too large to preview.";
        }
        return r;
    }
    LoadedModel r = LoadModel(bytes.data(), bytes.size());
    DecodeTextures(r.mesh);
    return r;
}

// ---------------------------------------------------------------- PNG via WIC

bool DecodePngFit(const std::vector<uint8_t>& png, int maxW, int maxH, int& w, int& h, std::vector<uint32_t>& px) {
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    ComPtr<IStream> mem;
    mem.Attach(SHCreateMemStream(png.data(), UINT(png.size())));
    if (!mem) return false;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    // PNG only: letting WIC guess would hand the bytes to any codec installed on this PC.
    if (FAILED(f->CreateDecoder(GUID_ContainerFormatPng, nullptr, &dec)) ||
        FAILED(dec->Initialize(mem.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(dec->GetFrame(0, &frame)))
        return false;
    UINT sw = 0, sh = 0;
    frame->GetSize(&sw, &sh);
    if (!sw || !sh) return false;
    double k = std::min(double(maxW) / sw, double(maxH) / sh);
    w = std::max(1, int(sw * k + 0.5));
    h = std::max(1, int(sh * k + 0.5));
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(f->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), UINT(w), UINT(h), WICBitmapInterpolationModeHighQualityCubic)) ||
        FAILED(f->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)))
        return false;
    px.resize(size_t(w) * h);
    return SUCCEEDED(conv->CopyPixels(nullptr, UINT(w * 4), UINT(px.size() * 4), reinterpret_cast<BYTE*>(px.data())));
}
