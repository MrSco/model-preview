#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string_view>

#include "mesh.h"

Bounds ComputeBounds(const Mesh& m) {
    Bounds b;
    if (m.verts.empty()) return b;
    // Only count vertices that triangles use: 3MF files can carry stray vertices.
    b.min = b.max = m.verts[m.idx.empty() ? 0 : m.idx[0]];
    for (uint32_t i : m.idx) {
        const V3& v = m.verts[i];
        if (v.x < b.min.x) b.min.x = v.x;
        if (v.y < b.min.y) b.min.y = v.y;
        if (v.z < b.min.z) b.min.z = v.z;
        if (v.x > b.max.x) b.max.x = v.x;
        if (v.y > b.max.y) b.max.y = v.y;
        if (v.z > b.max.z) b.max.z = v.z;
    }
    b.valid = !m.idx.empty();
    return b;
}

static bool LooksAscii(const uint8_t* d, size_t n);

// Coordinates past this (or infinite, or not numbers) are damage, not geometry.
static bool Sane(float v) { return std::fabs(v) < 1e15f; }

// Compilers' .obj files share the OBJ extension: ELF, and COFF for x64, x86, ARM64 and /bigobj.
static bool IsObjectCode(const uint8_t* d, size_t n) {
    if (n < 4) return false;
    if (std::memcmp(d, "\x7f" "ELF", 4) == 0) return true;
    const uint32_t a = d[0] | (d[1] << 8), b = d[2] | (d[3] << 8);
    return a == 0x8664 || a == 0x014C || a == 0xAA64 || a == 0xA641 || (a == 0 && b == 0xFFFF);
}

// Do the first triangles of a possible binary STL hold believable numbers? Random bytes read as
// floats are nearly always absurdly large or small.
static bool StlFloatsLookReal(const uint8_t* d, uint32_t count) {
    for (uint32_t t = 0; t < std::min(count, 64u); t++) {
        float v[9];
        std::memcpy(v, d + 84 + size_t(t) * 50 + 12, sizeof(v));
        for (float f : v)
            if (!Sane(f) || (f != 0 && std::fabs(f) < 1e-20f)) return false;
    }
    return true;
}

// Removes triangles with unusable corners, which would otherwise spoil the view of the rest.
static void DropBadTriangles(Mesh& m) {
    const size_t tris = m.triCount();
    size_t keep = 0;
    for (size_t t = 0; t < tris; t++) {
        bool ok = true;
        for (int k = 0; k < 3 && ok; k++) {
            const V3& v = m.verts[m.idx[t * 3 + k]];
            ok = Sane(v.x) && Sane(v.y) && Sane(v.z);
        }
        if (!ok) continue;
        if (keep != t) {
            for (int k = 0; k < 3; k++) m.idx[keep * 3 + k] = m.idx[t * 3 + k];
            if (!m.triColor.empty()) m.triColor[keep] = m.triColor[t];
            if (!m.triMat.empty()) m.triMat[keep] = m.triMat[t];
        }
        keep++;
    }
    m.idx.resize(keep * 3);
    if (!m.triColor.empty()) m.triColor.resize(keep);
    if (!m.triMat.empty()) m.triMat.resize(keep);
}

FileKind SniffKind(const uint8_t* d, size_t n) {
    if (n >= 4 && d[0] == 'P' && d[1] == 'K' && d[2] == 3 && d[3] == 4) return FileKind::ThreeMf;
    // STEP: "ISO-10303-21;" possibly after a BOM or whitespace.
    size_t i = 0;
    if (n >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) i = 3;
    while (i < n && i < 64 && (d[i] == ' ' || d[i] == '\r' || d[i] == '\n' || d[i] == '\t')) i++;
    if (n - i >= 12 && std::memcmp(d + i, "ISO-10303-21", 12) == 0) return FileKind::Step;

    auto startsWith = [&](size_t at, const char* s) {
        size_t len = std::strlen(s);
        return n - at >= len && std::memcmp(d + at, s, len) == 0;
    };
    if (startsWith(0, "glTF")) return FileKind::Gltf;
    if (startsWith(0, "Kaydara FBX Binary")) return FileKind::Fbx;
    if (startsWith(i, "; FBX")) return FileKind::Fbx;
    if (startsWith(i, "ply") && n - i > 3 && (d[i + 3] == '\n' || d[i + 3] == '\r')) return FileKind::Ply;

    // A binary STL whose size matches its triangle count is STL, whatever its header says.
    if (n >= 84) {
        uint32_t count = uint32_t(d[80] | (d[81] << 8) | (d[82] << 16) | (uint32_t(d[83]) << 24));
        if (uint64_t(84) + uint64_t(count) * 50 == n) return FileKind::Stl;
    }

    // The rest are text: look at the start of the file.
    const size_t probe = n < 65536 ? n : 65536;
    bool text = true;
    for (size_t k = 0; k < probe && text; k++) text = d[k] != 0;
    if (text) {
        // glTF JSON: an object with an "asset" member near the top.
        if (i < n && d[i] == '{') {
            std::string_view head(reinterpret_cast<const char*>(d), probe);
            if (head.find("\"asset\"") != head.npos) return FileKind::Gltf;
        }
        // IGES: fixed 80-column records, the first being a start ('S') record.
        size_t eol = 0;
        while (eol < probe && d[eol] != '\n' && d[eol] != '\r') eol++;
        if (eol == 80 && d[72] == 'S') return FileKind::Iges;
        if (!startsWith(i, "solid")) {
            // OBJ: lines starting "v " (vertices) and "f " (faces).
            std::string_view head(reinterpret_cast<const char*>(d), probe);
            bool v = head.rfind("v ", 0) == 0 || head.find("\nv ") != head.npos;
            bool f = head.find("\nf ") != head.npos || head.find("\no ") != head.npos ||
                     head.find("\ng ") != head.npos || head.find("\nvn ") != head.npos;
            if (v && (f || probe == 65536)) return FileKind::Obj;
        }
    }
    if (LooksAscii(d, n)) return FileKind::Stl;
    // Binary STL with a little extra at the end (some exporters pad). Anything else, such as a
    // compiler's .obj file, is not a model.
    if (n >= 84 && !IsObjectCode(d, n)) {
        uint32_t count = uint32_t(d[80] | (d[81] << 8) | (d[82] << 16) | (uint32_t(d[83]) << 24));
        uint64_t need = uint64_t(84) + uint64_t(count) * 50;
        if (count > 0 && need <= n && n - need <= 65536 && StlFloatsLookReal(d, count)) return FileKind::Stl;
    }
    return FileKind::Unknown;
}

// ---------------------------------------------------------------- STL

static bool LooksAscii(const uint8_t* d, size_t n) {
    size_t i = 0;
    while (i < n && (d[i] == ' ' || d[i] == '\t' || d[i] == '\r' || d[i] == '\n')) i++;
    if (n - i < 5 || std::memcmp(d + i, "solid", 5) != 0) return false;
    size_t probe = n < 4096 ? n : 4096;
    for (size_t k = i; k + 5 <= probe; k++)
        if (std::memcmp(d + k, "facet", 5) == 0 || std::memcmp(d + k, "endso", 5) == 0) return true;
    return false;
}

static const char* ParseFloat(const char* p, const char* end, float& v) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (p < end && *p == '+') p++;
    auto r = std::from_chars(p, end, v);
    if (r.ec != std::errc()) return nullptr;
    return r.ptr;
}

bool LoadStl(const uint8_t* d, size_t n, Mesh& m) {
    m = Mesh{};
    uint32_t count = n >= 84 ? uint32_t(d[80] | (d[81] << 8) | (d[82] << 16) | (uint32_t(d[83]) << 24)) : 0;
    bool exactBinary = n >= 84 && uint64_t(84) + uint64_t(count) * 50 == n;

    if (!exactBinary && LooksAscii(d, n)) {
        const char* p = reinterpret_cast<const char*>(d);
        const char* end = p + n;
        m.verts.reserve(n / 80);
        while (p < end) {
            const void* hit = std::memchr(p, 'v', size_t(end - p));
            if (!hit) break;
            p = static_cast<const char*>(hit);
            if (end - p >= 6 && std::memcmp(p, "vertex", 6) == 0) {
                p += 6;
                V3 v;
                if (!(p = ParseFloat(p, end, v.x))) return false;
                if (!(p = ParseFloat(p, end, v.y))) return false;
                if (!(p = ParseFloat(p, end, v.z))) return false;
                m.verts.push_back(v);
            } else {
                p++;
            }
        }
    } else {
        if (n < 84) return false;
        uint64_t avail = (n - 84) / 50;
        if (count > avail) count = uint32_t(avail);
        m.verts.resize(size_t(count) * 3);
        const uint8_t* p = d + 84 + 12;
        for (uint32_t t = 0; t < count; t++, p += 50) std::memcpy(&m.verts[size_t(t) * 3], p, 36);
    }
    size_t tris = m.verts.size() / 3;
    m.verts.resize(tris * 3);
    m.idx.resize(tris * 3);
    for (size_t i = 0; i < m.idx.size(); i++) m.idx[i] = uint32_t(i);
    return tris > 0;
}

// ---------------------------------------------------------------- dispatch

LoadedModel LoadModel(const uint8_t* data, size_t size) {
    LoadedModel r;
    try {
        switch (SniffKind(data, size)) {
            case FileKind::Stl:
                r.format = "STL";
                if (!LoadStl(data, size, r.mesh)) r.error = "No triangles found in this STL file.";
                break;
            case FileKind::ThreeMf:
                r.format = "3MF";
                if (!Load3mf(data, size, r) && r.error.empty()) r.error = "No printable objects found in this 3MF file.";
                break;
            case FileKind::Step:
            case FileKind::Iges:
                r.format = SniffKind(data, size) == FileKind::Step ? "STEP" : "IGES";
                r.error = "CAD files are meshed by StepMesher.exe.";
                break;
            case FileKind::Gltf:
                r.format = size >= 4 && std::memcmp(data, "glTF", 4) == 0 ? "GLB" : "glTF";
                if (!LoadGltf(data, size, r) && r.error.empty()) r.error = "No meshes found in this glTF file.";
                break;
            case FileKind::Fbx:
                r.format = "FBX";
                if (!LoadFbx(data, size, r) && r.error.empty()) r.error = "No meshes found in this FBX file.";
                break;
            case FileKind::Obj:
                r.format = "OBJ";
                if (!LoadObj(data, size, r) && r.error.empty()) r.error = "No faces found in this OBJ file.";
                break;
            case FileKind::Ply:
                r.format = "PLY";
                if (!LoadPly(data, size, r) && r.error.empty()) r.error = "No faces found in this PLY file.";
                break;
            default:
                r.error = IsObjectCode(data, size) ? "This is a compiler's object file, not a 3D model."
                                                   : "This doesn't look like a 3D model file.";
        }
        if (!r.mesh.empty()) {
            DropBadTriangles(r.mesh);
            if (r.mesh.empty()) r.error = "This file's coordinates are damaged.";
        }
    } catch (const std::bad_alloc&) {
        r.mesh = Mesh{};
        r.error = "The model is too large to preview.";
    } catch (const std::exception& e) {
        r.mesh = Mesh{};
        r.error = std::string("Could not read the file: ") + e.what();
    }
    return r;
}

// ---------------------------------------------------------------- mesh cache file

namespace {
const char kMagic[4] = {'M', 'P', 'M', '1'};
}

bool WriteMeshFile(const std::wstring& path, const Mesh& m) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") || !f) return false;
    uint32_t hdr[3] = {uint32_t(m.verts.size()), uint32_t(m.triCount()), m.triColor.empty() ? 0u : 1u};
    bool ok = fwrite(kMagic, 4, 1, f) == 1 && fwrite(hdr, sizeof(hdr), 1, f) == 1;
    if (ok && !m.verts.empty()) ok = fwrite(m.verts.data(), sizeof(V3), m.verts.size(), f) == m.verts.size();
    if (ok && !m.idx.empty()) ok = fwrite(m.idx.data(), 4, m.idx.size(), f) == m.idx.size();
    if (ok && hdr[2]) ok = fwrite(m.triColor.data(), 4, m.triColor.size(), f) == m.triColor.size();
    ok = (fclose(f) == 0) && ok;
    return ok;
}

bool ReadMeshFile(const std::wstring& path, Mesh& m) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return false;
    char magic[4];
    uint32_t hdr[3];
    bool ok = fread(magic, 4, 1, f) == 1 && std::memcmp(magic, kMagic, 4) == 0 && fread(hdr, sizeof(hdr), 1, f) == 1 &&
              hdr[0] < (1u << 28) && hdr[1] < (1u << 28);
    if (ok) {
        // The file must be exactly as long as its header says, before anything is allocated for it.
        const int64_t want = 16 + int64_t(hdr[0]) * 12 + int64_t(hdr[1]) * (hdr[2] ? 16 : 12);
        ok = _fseeki64(f, 0, SEEK_END) == 0 && _ftelli64(f) == want && _fseeki64(f, 16, SEEK_SET) == 0;
    }
    if (ok) {
        try {
            m.verts.resize(hdr[0]);
            m.idx.resize(size_t(hdr[1]) * 3);
            m.triColor.resize(hdr[2] ? hdr[1] : 0);
        } catch (...) {
            ok = false;
        }
    }
    if (ok && hdr[0]) ok = fread(m.verts.data(), sizeof(V3), hdr[0], f) == hdr[0];
    if (ok && hdr[1]) ok = fread(m.idx.data(), 4, m.idx.size(), f) == m.idx.size();
    if (ok && hdr[2]) ok = fread(m.triColor.data(), 4, m.triColor.size(), f) == m.triColor.size();
    fclose(f);
    if (ok)
        for (uint32_t i : m.idx)
            if (i >= hdr[0]) return false;
    if (ok) DropBadTriangles(m);
    return ok;
}
