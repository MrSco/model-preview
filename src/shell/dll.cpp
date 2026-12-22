#include <shlobj.h>
#include <shlwapi.h>

#include <new>
#include <string>
#include <vector>

#include "common.h"

HINSTANCE g_hInst = nullptr;
std::atomic<long> g_dllRefs{0};

namespace {

const wchar_t* kExtensions[] = {L".stl", L".3mf", L".step", L".stp", L".igs", L".iges", L".glb",
                                L".gltf", L".fbx", L".obj", L".ply"};
const wchar_t kPreviewHandlerKey[] = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
const wchar_t kThumbnailKey[] = L"{e357fccd-a995-4576-b01f-234630154e96}";
// A preview host of our own. Previewers that share Windows' AppID share one process, and ours gives up
// its rights (EnterSandbox in preview.cpp), which PDF or Office previewers may not expect.
const wchar_t kPrevhostAppId[] = L"{B5B6B1D0-6C0B-4B0E-9C55-3E1D7A4F2C81}";  // 64-bit prevhost.exe
const wchar_t kPreviewName[] = L"Model Preview 3D preview handler";
const wchar_t kThumbName[] = L"Model Preview 3D thumbnail provider";
// Where machine-wide mappings we replaced are kept (value name = key path, data = old CLSID).
const wchar_t kBackupKey[] = L"Software\\ModelPreview\\ReplacedHandlers";

class ClassFactory final : public IClassFactory {
public:
    explicit ClassFactory(HRESULT (*create)(REFIID, void**)) : create_(create) { DllAddRef(); }
    ~ClassFactory() { DllRelease(); }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        return create_(riid, ppv);
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        lock ? DllAddRef() : DllRelease();
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
    HRESULT (*create_)(REFIID, void**);
};

std::wstring GuidString(REFGUID g) {
    wchar_t buf[64];
    StringFromGUID2(g, buf, ARRAYSIZE(buf));
    return buf;
}

HRESULT SetString(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    HKEY h;
    LSTATUS s = RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr);
    if (s != ERROR_SUCCESS) return HRESULT_FROM_WIN32(s);
    s = RegSetValueExW(h, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return HRESULT_FROM_WIN32(s);
}

std::wstring GetString(HKEY root, const std::wstring& key) {
    wchar_t buf[128];
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return L"";
    return buf;
}

// Removes a shellex handler key only if it still points at our class.
void RemoveIfOurs(HKEY root, const std::wstring& key, const std::wstring& clsid) {
    if (_wcsicmp(GetString(root, key).c_str(), clsid.c_str()) == 0) RegDeleteTreeW(root, key.c_str());
}

bool KeyExists(HKEY root, const std::wstring& key) {
    HKEY h;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

std::vector<std::wstring> ValueNames(HKEY root, const std::wstring& key) {
    std::vector<std::wstring> names;
    HKEY h;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return names;
    for (DWORD i = 0;; ++i) {
        wchar_t name[1024];
        DWORD n = ARRAYSIZE(name);
        if (RegEnumValueW(h, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        names.emplace_back(name, n);
    }
    RegCloseKey(h);
    return names;
}

// Points a shellex handler key at our class, first recording what it held (empty = nothing) so
// ReleaseAll can put it back. Recorded in the same hive as the key.
HRESULT Claim(HKEY hive, const std::wstring& key, const std::wstring& clsid) {
    std::wstring old = GetString(hive, key);
    if (_wcsicmp(old.c_str(), clsid.c_str()) == 0) old.clear();  // already ours (an older install)
    bool recorded = false;
    for (auto& n : ValueNames(hive, kBackupKey)) recorded |= _wcsicmp(n.c_str(), key.c_str()) == 0;
    if (!recorded) {
        HRESULT hr = SetString(hive, kBackupKey, key.c_str(), old);
        if (FAILED(hr)) return hr;
    }
    return SetString(hive, key, nullptr, clsid);
}

void ReleaseAll(HKEY hive, std::initializer_list<std::wstring> ours) {
    for (auto& key : ValueNames(hive, kBackupKey)) {
        std::wstring cur = GetString(hive, key);
        bool isOurs = false;
        for (auto& c : ours) isOurs |= _wcsicmp(cur.c_str(), c.c_str()) == 0;
        if (!isOurs) continue;  // someone else has taken it since; leave theirs alone
        wchar_t buf[128] = {};
        DWORD size = sizeof(buf);
        RegGetValueW(hive, kBackupKey, key.c_str(), RRF_RT_REG_SZ, nullptr, buf, &size);
        if (buf[0]) SetString(hive, key, nullptr, buf);
        else RegDeleteTreeW(hive, key.c_str());
    }
    RegDeleteTreeW(hive, L"Software\\ModelPreview");
}

// Every key (hive, Software\Classes\X) whose shellex should point at us.
std::vector<std::pair<HKEY, std::wstring>> MappingTargets(bool machine) {
    const std::wstring classes = L"Software\\Classes\\";
    std::vector<std::pair<HKEY, std::wstring>> out;
    auto add = [&](HKEY h, const std::wstring& k) {
        for (auto& [oh, ok] : out)
            if (oh == h && _wcsicmp(ok.c_str(), k.c_str()) == 0) return;
        out.emplace_back(h, k);
    };
    for (auto ext : kExtensions) {
        std::wstring e = ext;
        add(HKEY_CURRENT_USER, classes + e);
        add(HKEY_CURRENT_USER, classes + L"SystemFileAssociations\\" + e);
        if (machine) {
            add(HKEY_LOCAL_MACHINE, classes + e);
            add(HKEY_LOCAL_MACHINE, classes + L"SystemFileAssociations\\" + e);
        }
        // ProgIDs the extension is linked to: its default value, Open With list, and the user's
        // chosen default app.
        std::vector<std::wstring> progIds;
        for (HKEY h : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            progIds.push_back(GetString(h, classes + e));
            for (auto& n : ValueNames(h, classes + e + L"\\OpenWithProgids")) progIds.push_back(n);
        }
        const std::wstring fe = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\" + e;
        for (auto sub : {L"\\UserChoice", L"\\UserChoiceLatest\\ProgId", L"\\UserChoiceLatest"}) {
            wchar_t buf[256] = {};
            DWORD size = sizeof(buf);
            if (RegGetValueW(HKEY_CURRENT_USER, (fe + sub).c_str(), L"ProgId", RRF_RT_REG_SZ, nullptr, buf, &size) ==
                ERROR_SUCCESS)
                progIds.push_back(buf);
        }
        for (auto& p : progIds) {
            // "Applications\f3d.exe" is what Open With → Always writes; claim that as well.
            if (p.empty() || p[0] == L'.') continue;
            for (HKEY h : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
                if (h == HKEY_LOCAL_MACHINE && !machine) continue;
                if (KeyExists(h, classes + p)) add(h, classes + p);
            }
        }
    }
    return out;
}

std::wstring ModulePath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(g_hInst, buf, ARRAYSIZE(buf));
    return std::wstring(buf, n);
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hInst = h;
        DisableThreadLibraryCalls(h);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() { return g_dllRefs == 0 ? S_OK : S_FALSE; }

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    HRESULT (*create)(REFIID, void**) = nullptr;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    DebugLog("DllGetClassObject %ls in %ls", GuidString(clsid).c_str(), exe);
    if (clsid == CLSID_ModelPreviewHandler) create = CreatePreviewHandler;
    else if (clsid == CLSID_ModelThumbnailProvider) create = CreateThumbnailProvider;
    else return CLASS_E_CLASSNOTAVAILABLE;
    auto* f = new (std::nothrow) ClassFactory(create);
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

bool IsElevated() {
    HANDLE token = nullptr;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    bool r = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
             GetTokenInformation(token, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
    if (token) CloseHandle(token);
    return r;
}

// The COM classes go machine-wide (HKLM) when we run elevated: Explorer's preview host
// (prevhost.exe) and its isolated thumbnail host only activate machine-wide classes.
// Without elevation we refuse: per-user classes only work when loaded inside Explorer itself, and
// a file someone else made should never be parsed there.
// The file type mappings are always per-user, where they take precedence over machine-wide ones.
STDAPI DllRegisterServer() {
    const bool machine = IsElevated();
    if (!machine) return HRESULT_FROM_WIN32(ERROR_ELEVATION_REQUIRED);
    const HKEY clsRoot = machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    const std::wstring classes = L"Software\\Classes\\";
    const std::wstring path = ModulePath();
    const std::wstring prev = GuidString(CLSID_ModelPreviewHandler);
    const std::wstring thumb = GuidString(CLSID_ModelThumbnailProvider);
    HRESULT hr = S_OK;
    auto ok = [&](HRESULT r) {
        if (FAILED(r) && SUCCEEDED(hr)) hr = r;
    };

    std::wstring pk = classes + L"CLSID\\" + prev;
    std::wstring tk = classes + L"CLSID\\" + thumb;
    if (machine) {
        // A per-user copy would shadow the machine-wide one.
        RegDeleteTreeW(HKEY_CURRENT_USER, pk.c_str());
        RegDeleteTreeW(HKEY_CURRENT_USER, tk.c_str());
    }
    ok(SetString(clsRoot, pk, nullptr, kPreviewName));
    ok(SetString(clsRoot, pk, L"DisplayName", kPreviewName));
    ok(SetString(clsRoot, pk, L"AppID", kPrevhostAppId));
    wchar_t sys[MAX_PATH];
    if (!GetSystemDirectoryW(sys, ARRAYSIZE(sys))) return HRESULT_FROM_WIN32(GetLastError());
    ok(SetString(clsRoot, classes + L"AppID\\" + kPrevhostAppId, nullptr, kPreviewName));
    ok(SetString(clsRoot, classes + L"AppID\\" + kPrevhostAppId, L"DllSurrogate", std::wstring(sys) + L"\\prevhost.exe"));
    // Keep Windows' sandbox: prevhost.exe runs preview handlers at low integrity unless they opt out
    // with DisableLowILProcessIsolation. Remove the opt-out an earlier version may have left.
    RegDeleteKeyValueW(clsRoot, pk.c_str(), L"DisableLowILProcessIsolation");
    ok(SetString(clsRoot, pk + L"\\InprocServer32", nullptr, path));
    ok(SetString(clsRoot, pk + L"\\InprocServer32", L"ThreadingModel", L"Apartment"));
    ok(SetString(clsRoot, L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers", prev.c_str(),
                 kPreviewName));

    ok(SetString(clsRoot, tk, nullptr, kThumbName));
    ok(SetString(clsRoot, tk + L"\\InprocServer32", nullptr, path));
    ok(SetString(clsRoot, tk + L"\\InprocServer32", L"ThreadingModel", L"Apartment"));
    RegDeleteKeyValueW(clsRoot, tk.c_str(), L"DisableProcessIsolation");  // stay in the thumbnail host

    // File type mappings. Explorer looks at the file type the extension is linked to (its ProgID,
    // e.g. F3D.stl or the default app's type) before the extension itself, and apps such as F3D
    // put their thumbnail handler there, so claim those too. Explorer only follows machine-wide
    // mappings for the extension keys; ProgIDs are claimed in whichever hive defines them.
    for (auto [key, value] : {std::pair{kPreviewHandlerKey, prev}, std::pair{kThumbnailKey, thumb}}) {
        for (auto& [hive, base] : MappingTargets(machine)) ok(Claim(hive, base + L"\\shellex\\" + key, value));
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return hr;
}

// Claims the per-user file types of whoever runs it. The installer is elevated, and when the
// person approving the prompt uses a different (admin) account, DllRegisterServer only sees that
// account's choices; the installer calls this again as the original user (ModelPreview.exe
// --register-user). Leaves the classes and machine-wide mappings alone.
extern "C" HRESULT __stdcall RegisterUser() {
    const std::wstring prev = GuidString(CLSID_ModelPreviewHandler);
    const std::wstring thumb = GuidString(CLSID_ModelThumbnailProvider);
    HRESULT hr = S_OK;
    for (auto [key, value] : {std::pair{kPreviewHandlerKey, prev}, std::pair{kThumbnailKey, thumb}}) {
        for (auto& [hive, base] : MappingTargets(false)) {
            HRESULT r = Claim(hive, base + L"\\shellex\\" + key, value);
            if (FAILED(r) && SUCCEEDED(hr)) hr = r;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return hr;
}

// The per-user half of DllUnregisterServer, for the same reason.
extern "C" HRESULT __stdcall UnregisterUser() {
    ReleaseAll(HKEY_CURRENT_USER, {GuidString(CLSID_ModelPreviewHandler), GuidString(CLSID_ModelThumbnailProvider)});
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

STDAPI DllUnregisterServer() {
    const std::wstring classes = L"Software\\Classes\\";
    const std::wstring prev = GuidString(CLSID_ModelPreviewHandler);
    const std::wstring thumb = GuidString(CLSID_ModelThumbnailProvider);
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) ReleaseAll(hive, {prev, thumb});
    // Mappings written before claims were recorded.
    for (auto ext : kExtensions) {
        for (std::wstring base : {classes + ext, classes + L"SystemFileAssociations\\" + ext}) {
            RemoveIfOurs(HKEY_CURRENT_USER, base + L"\\shellex\\" + kPreviewHandlerKey, prev);
            RemoveIfOurs(HKEY_CURRENT_USER, base + L"\\shellex\\" + kThumbnailKey, thumb);
        }
    }
    for (HKEY r : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {  // HKLM only succeeds when elevated
        RegDeleteTreeW(r, (classes + L"CLSID\\" + prev).c_str());
        RegDeleteTreeW(r, (classes + L"CLSID\\" + thumb).c_str());
        RegDeleteTreeW(r, (classes + L"AppID\\" + kPrevhostAppId).c_str());
        RegDeleteKeyValueW(r, L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers", prev.c_str());
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}
