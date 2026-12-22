// glTF/GLB, OBJ and PLY readers. Each turns the file into Model Preview's mesh: millimetres,
// Z up, with an optional colour per triangle.
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#define CGLTF_IMPLEMENTATION
#include "../vendor/cgltf/cgltf.h"

#include "mesh.h"
#include "picture_list.h"

namespace {

// Stop before a broken or hostile file eats all the memory: 40 million triangles.
constexpr size_t kMaxIndices = 3ull * 40'000'000;

uint8_t ToByte(float v) {
    v = v < 0 ? 0 : (v > 1 ? 1 : v);
    return uint8_t(v * 255.f + 0.5f);
}

uint32_t Argb(float r, float g, float b) {
    return 0xFF000000u | (uint32_t(ToByte(r)) << 16) | (uint32_t(ToByte(g)) << 8) | ToByte(b);
}

// glTF colours are linear; the renderer works with sRGB.
float LinearToSrgb(float c) {
    c = c < 0 ? 0 : (c > 1 ? 1 : c);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
}

void FinishColors(Mesh& m, bool anyColor) {
    if (!anyColor) m.triColor.clear();
}

// ---------------------------------------------------------------- glTF / GLB

// cgltf reads whatever offsets and counts the file states, and its own cgltf_validate can overflow
// on hostile ones, so check here that every element of an accessor lies inside loaded data.
// Written with subtractions and divisions only: nothing here can wrap around.
bool AccessorInBounds(const cgltf_accessor& a) {
    if (a.is_sparse || !a.buffer_view || a.count == 0) return false;  // cgltf can't read sparse ones singly
    const cgltf_buffer_view& v = *a.buffer_view;
    if (v.data || !v.buffer || !v.buffer->data) return false;
    if (v.offset > v.buffer->size || v.size > v.buffer->size - v.offset) return false;
    const cgltf_size elem = cgltf_calc_size(a.type, a.component_type);
    if (elem == 0 || a.offset > v.size || elem > v.size - a.offset) return false;
    if (a.count == 1) return true;
    return a.stride >= elem && a.count - 1 <= (v.size - a.offset - elem) / a.stride;
}

Wrap WrapOf(cgltf_wrap_mode w) {
    return w == cgltf_wrap_mode_clamp_to_edge ? Wrap::Clamp : w == cgltf_wrap_mode_mirrored_repeat ? Wrap::Mirror : Wrap::Repeat;
}

struct GltfReader {
    Mesh& out;
    PictureList pictures{out};
    std::unordered_map<const cgltf_image*, int> images;
    std::unordered_map<const cgltf_material*, uint32_t> materials;  // 1 + index into out.materials, 0 = no picture
    std::vector<std::vector<uint8_t>> unpacked;                     // pictures written into the JSON as text
    size_t unpackedBytes = 0;
    bool anyColor = false;
    bool badData = false;
    uint64_t work = 0;

    // The same mesh can be placed many times, so limit the total and not only the triangles kept.
    void spend(uint64_t n) {
        work += n;
        if (work > 600'000'000) throw std::runtime_error("it repeats its parts too many times.");
    }

    int image(const cgltf_image* im) {
        auto [it, fresh] = images.try_emplace(im, -1);
        if (!fresh) return it->second;
        if (const cgltf_buffer_view* v = im->buffer_view) {
            if (v->data || !v->buffer || !v->buffer->data || v->offset > v->buffer->size || v->size > v->buffer->size - v->offset)
                return -1;
            it->second = pictures.add(static_cast<const uint8_t*>(v->buffer->data) + v->offset, v->size);
        } else if (im->uri && std::strncmp(im->uri, "data:", 5) == 0) {  // any other address is never opened
            const char* comma = std::strchr(im->uri, ',');
            if (!comma || comma - im->uri < 7 || std::strncmp(comma - 7, ";base64", 7) != 0) return -1;
            std::string_view text(comma + 1);
            while (!text.empty() && text.back() == '=') text.remove_suffix(1);
            const size_t size = text.size() / 4 * 3 + text.size() % 4 * 3 / 4;
            if (!size || size > (size_t(512) << 20) - unpackedBytes) return -1;
            const cgltf_options opt{};
            void* raw = nullptr;
            if (cgltf_load_buffer_base64(&opt, size, text.data(), &raw) != cgltf_result_success) return -1;
            struct Free {
                void* p;
                ~Free() { std::free(p); }
            } guard{raw};
            unpackedBytes += size;
            const uint8_t* b = static_cast<const uint8_t*>(raw);
            unpacked.emplace_back(b, b + size);
            it->second = pictures.add(unpacked.back().data(), size);
        }
        return it->second;
    }

    static const cgltf_texture_view* PictureOf(const cgltf_material* mat) {
        if (!mat) return nullptr;
        if (mat->has_pbr_metallic_roughness && mat->pbr_metallic_roughness.base_color_texture.texture)
            return &mat->pbr_metallic_roughness.base_color_texture;
        if (mat->has_pbr_specular_glossiness && mat->pbr_specular_glossiness.diffuse_texture.texture)
            return &mat->pbr_specular_glossiness.diffuse_texture;
        return nullptr;
    }

    uint32_t material(const cgltf_material* mat, const cgltf_texture_view& view) {
        auto [it, fresh] = materials.try_emplace(mat, 0);
        if (!fresh) return it->second;
        const int im = view.texture->image ? image(view.texture->image) : -1;
        if (im < 0) return 0;
        Material m;
        m.image = uint32_t(im);
        if (const cgltf_sampler* s = view.texture->sampler) {
            m.wrapU = WrapOf(s->wrap_s);
            m.wrapV = WrapOf(s->wrap_t);
        }
        // Nothing is drawn half see-through: a blended material only loses its nearly invisible parts.
        if (mat->alpha_mode == cgltf_alpha_mode_mask) m.cutoff = mat->alpha_cutoff;
        else if (mat->alpha_mode == cgltf_alpha_mode_blend) m.cutoff = 0.2f;
        if (!(m.cutoff >= 0 && m.cutoff <= 1)) m.cutoff = 0.5f;
        out.materials.push_back(m);
        return it->second = uint32_t(out.materials.size());
    }

    void primitive(const cgltf_primitive& p, const float* world) {
        if (p.type != cgltf_primitive_type_triangles && p.type != cgltf_primitive_type_triangle_strip &&
            p.type != cgltf_primitive_type_triangle_fan)
            return;
        spend(1 + p.attributes_count);
        const cgltf_accessor* pos = nullptr;
        const cgltf_accessor* col = nullptr;
        for (cgltf_size a = 0; a < p.attributes_count; a++) {
            const cgltf_attribute& at = p.attributes[a];
            if (at.type == cgltf_attribute_type_position) pos = at.data;
            else if (at.type == cgltf_attribute_type_color && at.index == 0) col = at.data;
        }
        if (!pos || pos->count == 0) return;
        if (pos->type != cgltf_type_vec3 || !AccessorInBounds(*pos) || (p.indices && !AccessorInBounds(*p.indices))) {
            badData = true;
            return;
        }
        if (col && !AccessorInBounds(*col)) col = nullptr;
        spend(pos->count);
        if (p.indices) spend(p.indices->count);
        if (pos->count > kMaxIndices - out.verts.size()) throw std::bad_alloc();

        float base[4] = {1, 1, 1, 1};
        bool hasBase = false;
        if (p.material && p.material->has_pbr_metallic_roughness) {
            std::memcpy(base, p.material->pbr_metallic_roughness.base_color_factor, sizeof(base));
            hasBase = true;
        } else if (p.material && p.material->has_pbr_specular_glossiness) {
            std::memcpy(base, p.material->pbr_specular_glossiness.diffuse_factor, sizeof(base));
            hasBase = true;
        }

        // The picture, and which set of coordinates places it.
        uint32_t mat = 0;
        const cgltf_accessor* tex = nullptr;
        const cgltf_texture_view* view = PictureOf(p.material);
        if (view) {
            const int set = view->has_transform && view->transform.has_texcoord ? view->transform.texcoord : view->texcoord;
            for (cgltf_size a = 0; a < p.attributes_count; a++)
                if (p.attributes[a].type == cgltf_attribute_type_texcoord && p.attributes[a].index == set) tex = p.attributes[a].data;
            if (tex && tex->type == cgltf_type_vec2 && AccessorInBounds(*tex)) mat = material(p.material, *view);
        }
        const cgltf_texture_transform tr = mat && view->has_transform ? view->transform : cgltf_texture_transform{{0, 0}, 0, {1, 1}, 0, 0};
        const double cosR = std::cos(tr.rotation), sinR = std::sin(tr.rotation);
        if (mat) out.uv.resize(out.verts.size());

        const uint32_t first = uint32_t(out.verts.size());
        std::vector<uint32_t> vcol;
        if (col) vcol.reserve(pos->count);
        for (cgltf_size v = 0; v < pos->count; v++) {
            float q[3] = {0, 0, 0};
            cgltf_accessor_read_float(pos, v, q, 3);
            float x = world[0] * q[0] + world[4] * q[1] + world[8] * q[2] + world[12];
            float y = world[1] * q[0] + world[5] * q[1] + world[9] * q[2] + world[13];
            float z = world[2] * q[0] + world[6] * q[1] + world[10] * q[2] + world[14];
            // glTF is metres with Y up; we use millimetres with Z up.
            out.verts.push_back({x * 1000.f, -z * 1000.f, y * 1000.f});
            if (mat) {
                float t[2] = {0, 0};
                if (v < tex->count) cgltf_accessor_read_float(tex, v, t, 2);
                const double su = double(t[0]) * tr.scale[0], sv = double(t[1]) * tr.scale[1];
                out.uv.push_back(PictureList::Clean(tr.offset[0] + cosR * su + sinR * sv, tr.offset[1] - sinR * su + cosR * sv));
            }
            if (col) {
                float c[4] = {1, 1, 1, 1};
                cgltf_accessor_read_float(col, v < col->count ? v : 0, c, col->type == cgltf_type_vec4 ? 4 : 3);
                vcol.push_back(Argb(LinearToSrgb(c[0] * base[0]), LinearToSrgb(c[1] * base[1]),
                                    LinearToSrgb(c[2] * base[2])));
            }
        }
        const uint32_t flat = (hasBase || col) ? Argb(LinearToSrgb(base[0]), LinearToSrgb(base[1]), LinearToSrgb(base[2])) : 0;
        if (flat || col) anyColor = true;

        if (mat) out.triMat.resize(out.triCount());
        const cgltf_size n = p.indices ? p.indices->count : pos->count;
        auto index = [&](cgltf_size k) -> uint32_t {
            return uint32_t(p.indices ? cgltf_accessor_read_index(p.indices, k) : k);
        };
        auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
            if (a >= pos->count || b >= pos->count || c >= pos->count) return;
            if (out.idx.size() >= kMaxIndices) throw std::bad_alloc();
            out.idx.insert(out.idx.end(), {first + a, first + b, first + c});
            if (mat) out.triMat.push_back(mat);
            if (col) {
                // Average the three corner colours: the renderer colours whole triangles.
                uint32_t ca = vcol[a], cb = vcol[b], cc = vcol[c];
                auto ch = [&](int s) { return ((ca >> s & 255) + (cb >> s & 255) + (cc >> s & 255)) / 3; };
                out.triColor.push_back(0xFF000000u | (ch(16) << 16) | (ch(8) << 8) | ch(0));
            } else {
                out.triColor.push_back(flat);
            }
        };
        if (p.type == cgltf_primitive_type_triangles) {
            for (cgltf_size k = 0; k + 2 < n; k += 3) tri(index(k), index(k + 1), index(k + 2));
        } else if (p.type == cgltf_primitive_type_triangle_strip) {
            for (cgltf_size k = 0; k + 2 < n; k++)
                (k & 1) ? tri(index(k + 1), index(k), index(k + 2)) : tri(index(k), index(k + 1), index(k + 2));
        } else {
            for (cgltf_size k = 1; k + 1 < n; k++) tri(index(0), index(k), index(k + 1));
        }
    }

    void node(const cgltf_node* nd, int depth) {
        spend(16);
        if (!nd || depth > 64) return;
        if (nd->mesh) {
            float world[16];
            cgltf_node_transform_world(nd, world);
            for (cgltf_size i = 0; i < nd->mesh->primitives_count; i++) primitive(nd->mesh->primitives[i], world);
        }
        for (cgltf_size i = 0; i < nd->children_count; i++) node(nd->children[i], depth + 1);
    }
};

}  // namespace

bool LoadGltf(const uint8_t* data, size_t size, LoadedModel& r) {
    cgltf_options opt{};
    cgltf_data* gl = nullptr;
    if (cgltf_parse(&opt, data, size, &gl) != cgltf_result_success) {
        r.error = "Could not read this glTF file.";
        return false;
    }
    struct Free {
        cgltf_data* d;
        ~Free() { cgltf_free(d); }
    } guard{gl};

    for (cgltf_size i = 0; i < gl->extensions_required_count; i++) {
        std::string_view e = gl->extensions_required[i];
        if (e == "KHR_draco_mesh_compression" || e == "EXT_meshopt_compression") {
            r.error = "This file uses " + std::string(e == "KHR_draco_mesh_compression" ? "Draco" : "meshopt") +
                      " compression, which Model Preview can't read yet.";
            return false;
        }
    }
    // A preview only gets the one file, so data kept in separate files can't be read.
    for (cgltf_size i = 0; i < gl->buffers_count; i++) {
        const char* uri = gl->buffers[i].uri;
        if (uri && std::strncmp(uri, "data:", 5) != 0) {
            r.error = "This glTF file keeps its data in a separate file, which a preview can't open. "
                      "GLB files, and .gltf files with the data embedded, work.";
            return false;
        }
    }
    if (cgltf_load_buffers(&opt, gl, nullptr) != cgltf_result_success) {
        r.error = "Could not read this glTF file's data.";
        return false;
    }

    GltfReader rd{r.mesh};
    if (gl->scene || gl->scenes_count) {
        const cgltf_scene* sc = gl->scene ? gl->scene : &gl->scenes[0];
        for (cgltf_size i = 0; i < sc->nodes_count; i++) rd.node(sc->nodes[i], 0);
    } else {
        for (cgltf_size i = 0; i < gl->nodes_count; i++)
            if (!gl->nodes[i].parent) rd.node(&gl->nodes[i], 0);
    }
    // Meshes not placed in any scene: show them untransformed.
    if (r.mesh.empty()) {
        const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        for (cgltf_size m = 0; m < gl->meshes_count; m++)
            for (cgltf_size p = 0; p < gl->meshes[m].primitives_count; p++) rd.primitive(gl->meshes[m].primitives[p], id);
    }
    FinishColors(r.mesh, rd.anyColor);
    if (r.mesh.images.empty()) {
        r.mesh.dropTextures();
    } else {
        r.mesh.uv.resize(r.mesh.verts.size());
        r.mesh.triMat.resize(r.mesh.triCount());
    }
    if (r.mesh.empty() && rd.badData) r.error = "This glTF file is damaged, or stores its shapes in a way Model Preview can't read.";
    return !r.mesh.empty();
}

// ---------------------------------------------------------------- OBJ

namespace {

const char* SkipSpace(const char* p, const char* e) {
    while (p < e && (*p == ' ' || *p == '\t')) p++;
    return p;
}

const char* ReadFloat(const char* p, const char* e, float& v) {
    p = SkipSpace(p, e);
    if (p < e && *p == '+') p++;
    auto res = std::from_chars(p, e, v);
    return res.ec == std::errc() ? res.ptr : nullptr;
}

}  // namespace

bool LoadObj(const uint8_t* data, size_t size, LoadedModel& r) {
    Mesh& m = r.mesh;
    const char* p = reinterpret_cast<const char*>(data);
    const char* end = p + size;
    std::vector<uint32_t> vcol;  // per vertex, 0 = none
    bool anyColor = false;
    std::vector<int64_t> poly;
    while (p < end) {
        const char* eol = static_cast<const char*>(std::memchr(p, '\n', size_t(end - p)));
        if (!eol) eol = end;
        const char* q = SkipSpace(p, eol);
        if (eol - q >= 2 && q[0] == 'v' && (q[1] == ' ' || q[1] == '\t')) {
            V3 v{0, 0, 0};
            const char* s = q + 1;
            if ((s = ReadFloat(s, eol, v.x)) && (s = ReadFloat(s, eol, v.y)) && (s = ReadFloat(s, eol, v.z))) {
                m.verts.push_back(v);
                float c[3];
                const char* t = s;
                if ((t = ReadFloat(t, eol, c[0])) && (t = ReadFloat(t, eol, c[1])) && (t = ReadFloat(t, eol, c[2]))) {
                    vcol.push_back(Argb(c[0], c[1], c[2]));
                    anyColor = true;
                } else {
                    vcol.push_back(0);
                }
            }
        } else if (eol - q >= 2 && q[0] == 'f' && (q[1] == ' ' || q[1] == '\t')) {
            poly.clear();
            const char* s = q + 1;
            while (true) {
                s = SkipSpace(s, eol);
                if (s >= eol || *s == '\r' || *s == '#') break;
                int64_t idx = 0;
                auto res = std::from_chars(s, eol, idx);
                if (res.ec != std::errc()) break;
                // 1-based; negative counts back from the latest vertex.
                int64_t at = idx > 0 ? idx - 1 : int64_t(m.verts.size()) + idx;
                poly.push_back(at);
                s = res.ptr;
                while (s < eol && *s != ' ' && *s != '\t' && *s != '\r') s++;  // skip /vt/vn
            }
            for (size_t k = 1; k + 1 < poly.size(); k++) {
                int64_t a = poly[0], b = poly[k], c = poly[k + 1];
                int64_t nv = int64_t(m.verts.size());
                if (a < 0 || b < 0 || c < 0 || a >= nv || b >= nv || c >= nv) continue;
                if (m.idx.size() >= kMaxIndices) throw std::bad_alloc();
                m.idx.insert(m.idx.end(), {uint32_t(a), uint32_t(b), uint32_t(c)});
                uint32_t ca = vcol[size_t(a)], cb = vcol[size_t(b)], cc = vcol[size_t(c)];
                if (ca && cb && cc) {
                    auto ch = [&](int sh) { return ((ca >> sh & 255) + (cb >> sh & 255) + (cc >> sh & 255)) / 3; };
                    m.triColor.push_back(0xFF000000u | (ch(16) << 16) | (ch(8) << 8) | ch(0));
                } else {
                    m.triColor.push_back(0);
                }
            }
        }
        p = eol + 1;
    }
    FinishColors(m, anyColor);
    return !m.empty();
}

// ---------------------------------------------------------------- PLY

namespace {

enum class PlyType { None, I8, U8, I16, U16, I32, U32, F32, F64 };

PlyType ParsePlyType(std::string_view s) {
    if (s == "char" || s == "int8") return PlyType::I8;
    if (s == "uchar" || s == "uint8") return PlyType::U8;
    if (s == "short" || s == "int16") return PlyType::I16;
    if (s == "ushort" || s == "uint16") return PlyType::U16;
    if (s == "int" || s == "int32") return PlyType::I32;
    if (s == "uint" || s == "uint32") return PlyType::U32;
    if (s == "float" || s == "float32") return PlyType::F32;
    if (s == "double" || s == "float64") return PlyType::F64;
    return PlyType::None;
}

size_t PlySize(PlyType t) {
    switch (t) {
        case PlyType::I8: case PlyType::U8: return 1;
        case PlyType::I16: case PlyType::U16: return 2;
        case PlyType::I32: case PlyType::U32: case PlyType::F32: return 4;
        case PlyType::F64: return 8;
        default: return 0;
    }
}

struct PlyProp {
    std::string name;
    PlyType type = PlyType::None;
    PlyType countType = PlyType::None;  // set for list properties
};

struct PlyElement {
    std::string name;
    uint64_t count = 0;
    std::vector<PlyProp> props;
};

class PlyIn {
public:
    PlyIn(const uint8_t* p, const uint8_t* e, int fmt) : p_(p), e_(e), fmt_(fmt) {}

    double read(PlyType t) {
        if (fmt_ == 0) return readAscii();
        size_t n = PlySize(t);
        if (size_t(e_ - p_) < n) throw std::runtime_error("PLY data ends early");
        uint8_t b[8];
        std::memcpy(b, p_, n);
        p_ += n;
        if (fmt_ == 2) std::reverse(b, b + n);
        switch (t) {
            case PlyType::I8: return double(int8_t(b[0]));
            case PlyType::U8: return double(b[0]);
            case PlyType::I16: { int16_t v; std::memcpy(&v, b, 2); return v; }
            case PlyType::U16: { uint16_t v; std::memcpy(&v, b, 2); return v; }
            case PlyType::I32: { int32_t v; std::memcpy(&v, b, 4); return v; }
            case PlyType::U32: { uint32_t v; std::memcpy(&v, b, 4); return v; }
            case PlyType::F32: { float v; std::memcpy(&v, b, 4); return v; }
            case PlyType::F64: { double v; std::memcpy(&v, b, 8); return v; }
            default: throw std::runtime_error("bad PLY type");
        }
    }

    size_t left() const { return size_t(e_ - p_); }

private:
    double readAscii() {
        while (p_ < e_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\r' || *p_ == '\n')) p_++;
        double v = 0;
        const char* s = reinterpret_cast<const char*>(p_);
        auto res = std::from_chars(s, reinterpret_cast<const char*>(e_), v);
        if (res.ec != std::errc()) throw std::runtime_error("PLY number expected");
        p_ = reinterpret_cast<const uint8_t*>(res.ptr);
        return v;
    }

    const uint8_t* p_;
    const uint8_t* e_;
    int fmt_;  // 0 ascii, 1 little endian, 2 big endian
};

}  // namespace

bool LoadPly(const uint8_t* data, size_t size, LoadedModel& r) {
    Mesh& m = r.mesh;
    // Header: text lines up to "end_header".
    std::string_view all(reinterpret_cast<const char*>(data), size);
    size_t hdrEnd = all.find("end_header");
    if (hdrEnd == all.npos) {
        r.error = "This PLY file has no header.";
        return false;
    }
    size_t bodyAt = all.find('\n', hdrEnd);
    bodyAt = bodyAt == all.npos ? size : bodyAt + 1;

    int fmt = -1;
    std::vector<PlyElement> elems;
    size_t pos = 0;
    while (pos < hdrEnd) {
        size_t nl = all.find('\n', pos);
        std::string_view line = all.substr(pos, (nl == all.npos ? size : nl) - pos);
        pos = nl == all.npos ? size : nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        std::vector<std::string_view> w;
        for (size_t a = 0; a < line.size();) {
            while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) a++;
            size_t b = a;
            while (b < line.size() && line[b] != ' ' && line[b] != '\t') b++;
            if (b > a) w.push_back(line.substr(a, b - a));
            a = b;
        }
        if (w.empty()) continue;
        if (w[0] == "format" && w.size() >= 2) {
            fmt = w[1] == "ascii" ? 0 : w[1] == "binary_little_endian" ? 1 : w[1] == "binary_big_endian" ? 2 : -1;
        } else if (w[0] == "element" && w.size() >= 3) {
            PlyElement e;
            e.name = std::string(w[1]);
            std::from_chars(w[2].data(), w[2].data() + w[2].size(), e.count);
            elems.push_back(std::move(e));
        } else if (w[0] == "property" && !elems.empty()) {
            PlyProp pr;
            if (w.size() >= 5 && w[1] == "list") {
                pr.countType = ParsePlyType(w[2]);
                pr.type = ParsePlyType(w[3]);
                pr.name = std::string(w[4]);
            } else if (w.size() >= 3) {
                pr.type = ParsePlyType(w[1]);
                pr.name = std::string(w[2]);
            }
            if (pr.type == PlyType::None) {
                r.error = "This PLY file uses a value type Model Preview doesn't know.";
                return false;
            }
            elems.back().props.push_back(std::move(pr));
        }
    }
    if (fmt < 0) {
        r.error = "This PLY file's format isn't supported.";
        return false;
    }

    PlyIn in(data + bodyAt, data + size, fmt);
    std::vector<uint32_t> vcol;
    bool anyColor = false;
    for (const PlyElement& e : elems) {
        if (e.props.empty()) continue;  // its rows take no space, so any count would be believed
        const bool isVertex = e.name == "vertex", isFace = e.name == "face";
        int ix = -1, iy = -1, iz = -1, ir = -1, ig = -1, ib = -1, iFace = -1;
        for (int k = 0; k < int(e.props.size()); k++) {
            const std::string& n = e.props[k].name;
            if (n == "x") ix = k;
            else if (n == "y") iy = k;
            else if (n == "z") iz = k;
            else if (n == "red" || n == "r" || n == "diffuse_red") ir = k;
            else if (n == "green" || n == "g" || n == "diffuse_green") ig = k;
            else if (n == "blue" || n == "b" || n == "diffuse_blue") ib = k;
            else if ((n == "vertex_indices" || n == "vertex_index") && e.props[k].countType != PlyType::None) iFace = k;
        }
        const bool hasColor = isVertex && ir >= 0 && ig >= 0 && ib >= 0;
        if (isVertex) {
            if (e.count > kMaxIndices - m.verts.size()) throw std::bad_alloc();
            // Every row takes at least a byte per property, so the file's size limits how many are real.
            m.verts.reserve(m.verts.size() + size_t(std::min<uint64_t>(e.count, in.left() / e.props.size())));
        }
        std::vector<double> vals(e.props.size());
        std::vector<int64_t> poly;
        for (uint64_t row = 0; row < e.count; row++) {
            for (int k = 0; k < int(e.props.size()); k++) {
                const PlyProp& pr = e.props[k];
                if (pr.countType == PlyType::None) {
                    vals[k] = in.read(pr.type);
                    continue;
                }
                const double stated = in.read(pr.countType);
                if (!(stated >= 0) || stated > double(in.left())) throw std::runtime_error("bad PLY list length");
                const uint64_t cnt = uint64_t(stated);
                if (k == iFace && isFace) {
                    poly.clear();
                    for (uint64_t c = 0; c < cnt; c++) poly.push_back(int64_t(in.read(pr.type)));
                    for (size_t t = 1; t + 1 < poly.size(); t++) {
                        int64_t a = poly[0], b = poly[t], c = poly[t + 1];
                        int64_t nv = int64_t(m.verts.size());
                        if (a < 0 || b < 0 || c < 0 || a >= nv || b >= nv || c >= nv) continue;
                        if (m.idx.size() >= kMaxIndices) throw std::bad_alloc();
                        m.idx.insert(m.idx.end(), {uint32_t(a), uint32_t(b), uint32_t(c)});
                        {
                            uint32_t ca = vcol[size_t(a)], cb = vcol[size_t(b)], cc = vcol[size_t(c)];
                            auto ch = [&](int sh) { return ((ca >> sh & 255) + (cb >> sh & 255) + (cc >> sh & 255)) / 3; };
                            m.triColor.push_back(ca && cb && cc ? 0xFF000000u | (ch(16) << 16) | (ch(8) << 8) | ch(0) : 0);
                        }
                    }
                } else {
                    for (uint64_t c = 0; c < cnt; c++) in.read(pr.type);
                }
            }
            if (isVertex && ix >= 0 && iy >= 0 && iz >= 0) {
                m.verts.push_back({float(vals[ix]), float(vals[iy]), float(vals[iz])});
                if (hasColor) {
                    // Integer channels are 0-255, float channels 0-1.
                    bool ints = PlySize(e.props[ir].type) <= 2 && e.props[ir].type != PlyType::F32;
                    float s = ints ? 1.f / 255.f : 1.f;
                    vcol.push_back(Argb(float(vals[ir]) * s, float(vals[ig]) * s, float(vals[ib]) * s));
                    anyColor = true;
                } else {
                    vcol.push_back(0);  // one entry per vertex, always: faces look colours up by vertex
                }
            }
        }
    }
    FinishColors(m, anyColor);
    if (m.empty() && !m.verts.empty())
        r.error = "This PLY file is a point cloud (points only, no surfaces, as in 3D scans and Gaussian "
                  "splats). Model Preview only draws surfaces.";
    return !m.empty();
}
