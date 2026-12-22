// 3MF reader: core spec meshes, components and build items, the production extension
// (objects in other model parts via p:path), base materials and colour groups, plus
// Bambu Studio / OrcaSlicer project extras (filament colours, skipping modifier parts).
#include <charconv>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

#include "mesh.h"
#include "zip.h"

namespace {

using sv = std::string_view;

struct Attr {
    sv name, value;
};

sv Local(sv n) {
    size_t c = n.rfind(':');
    return c == sv::npos ? n : n.substr(c + 1);
}

bool IsWs(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Minimal pull scanner for the small, regular XML that 3MF uses. Names lose their namespace prefix.
class Xml {
public:
    enum Kind { Start, End, Eof };

    Xml(const uint8_t* d, size_t n) : p_(reinterpret_cast<const char*>(d)), end_(p_ + n) {}

    Kind next(sv& name, bool& selfClose, std::vector<Attr>& attrs) {
        attrs.clear();
        selfClose = false;
        for (;;) {
            const char* lt = static_cast<const char*>(std::memchr(p_, '<', size_t(end_ - p_)));
            if (!lt) {
                p_ = end_;
                return Eof;
            }
            p_ = lt + 1;
            if (p_ >= end_) return Eof;
            if (*p_ == '?') {
                skipPast("?>");
                continue;
            }
            if (*p_ == '!') {
                if (startsWith("!--")) skipPast("-->");
                else if (startsWith("![CDATA[")) skipPast("]]>");
                else skipPast(">");
                continue;
            }
            if (*p_ == '/') {
                const char* s = ++p_;
                while (p_ < end_ && *p_ != '>' && !IsWs(*p_)) p_++;
                name = Local(sv(s, size_t(p_ - s)));
                skipPast(">");
                return End;
            }
            const char* s = p_;
            while (p_ < end_ && !IsWs(*p_) && *p_ != '>' && *p_ != '/') p_++;
            name = Local(sv(s, size_t(p_ - s)));
            for (;;) {
                while (p_ < end_ && IsWs(*p_)) p_++;
                if (p_ >= end_) return Eof;
                if (*p_ == '>') {
                    p_++;
                    return Start;
                }
                if (*p_ == '/') {
                    selfClose = true;
                    skipPast(">");
                    return Start;
                }
                const char* an = p_;
                while (p_ < end_ && *p_ != '=' && !IsWs(*p_) && *p_ != '>' && *p_ != '/') p_++;
                if (p_ == an) {
                    p_++;
                    continue;
                }
                sv aname(an, size_t(p_ - an));
                while (p_ < end_ && IsWs(*p_)) p_++;
                if (p_ >= end_ || *p_ != '=') continue;
                p_++;
                while (p_ < end_ && IsWs(*p_)) p_++;
                if (p_ >= end_) return Eof;
                char q = *p_;
                if (q != '"' && q != '\'') continue;
                const char* vs = ++p_;
                const char* ve = static_cast<const char*>(std::memchr(p_, q, size_t(end_ - p_)));
                if (!ve) {
                    p_ = end_;
                    return Eof;
                }
                attrs.push_back({Local(aname), sv(vs, size_t(ve - vs))});
                p_ = ve + 1;
            }
        }
    }

private:
    bool startsWith(const char* s) const {
        size_t n = std::strlen(s);
        return size_t(end_ - p_) >= n && std::memcmp(p_, s, n) == 0;
    }
    void skipPast(const char* pat) {
        sv rest(p_, size_t(end_ - p_));
        size_t f = rest.find(pat);
        p_ = f == sv::npos ? end_ : p_ + f + std::strlen(pat);
    }
    const char* p_;
    const char* end_;
};

const sv* FindAttr(const std::vector<Attr>& a, sv name) {
    for (auto& x : a)
        if (x.name == name) return &x.value;
    return nullptr;
}

bool ParseU32(const sv* s, uint32_t& v) {
    if (!s) return false;
    auto r = std::from_chars(s->data(), s->data() + s->size(), v);
    return r.ec == std::errc();
}

float ParseF(const sv* s) {
    if (!s) return 0.f;
    const char* b = s->data();
    const char* e = b + s->size();
    while (b < e && (IsWs(*b) || *b == '+')) b++;
    float v = 0.f;
    std::from_chars(b, e, v);
    return v;
}

int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "#RRGGBB" or "#RRGGBBAA" -> 0xFFRRGGBB (alpha forced opaque), 0 if unparseable.
uint32_t ParseColor(sv s) {
    while (!s.empty() && IsWs(s.front())) s.remove_prefix(1);
    if (s.size() < 7 || s[0] != '#') return 0;
    uint32_t rgb = 0;
    for (int i = 1; i <= 6; i++) {
        int h = Hex(s[i]);
        if (h < 0) return 0;
        rgb = (rgb << 4) | uint32_t(h);
    }
    return 0xFF000000u | rgb;
}

struct Mat {
    float m[4][3];
    static Mat Identity() {
        Mat r{};
        r.m[0][0] = r.m[1][1] = r.m[2][2] = 1.f;
        return r;
    }
    V3 apply(const V3& p) const {
        return {p.x * m[0][0] + p.y * m[1][0] + p.z * m[2][0] + m[3][0],
                p.x * m[0][1] + p.y * m[1][1] + p.z * m[2][1] + m[3][1],
                p.x * m[0][2] + p.y * m[1][2] + p.z * m[2][2] + m[3][2]};
    }
};

// 3MF uses row vectors: p' = p * A * B applies A first.
Mat Then(const Mat& a, const Mat& b) {
    Mat c{};
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 3; j++) {
            float s = 0;
            for (int k = 0; k < 3; k++) s += a.m[i][k] * b.m[k][j];
            if (i == 3) s += b.m[3][j];
            c.m[i][j] = s;
        }
    return c;
}

Mat ParseTransform(const sv* s) {
    Mat r = Mat::Identity();
    if (!s) return r;
    const char* p = s->data();
    const char* e = p + s->size();
    float v[12];
    for (int i = 0; i < 12; i++) {
        while (p < e && (IsWs(*p) || *p == '+')) p++;
        auto res = std::from_chars(p, e, v[i]);
        if (res.ec != std::errc()) return Mat::Identity();
        p = res.ptr;
    }
    for (int i = 0; i < 12; i++) r.m[i / 3][i % 3] = v[i];
    return r;
}

struct Component {
    std::string path;
    uint32_t obj = 0;
    Mat t;
};

struct Object {
    bool render = true;
    uint32_t color = 0;  // from the object's pid/pindex
    std::vector<V3> v;
    std::vector<uint32_t> t;
    std::vector<uint32_t> tc;  // per-triangle colour, 0 = none
    bool anyTriColor = false;
    std::vector<Component> comps;
};

struct BuildItem {
    std::string path;
    uint32_t obj = 0;
    Mat t;
};

struct Model {
    std::unordered_map<uint32_t, Object> objects;
    std::vector<BuildItem> build;
    double unit = 1.0;
};

double UnitScale(sv u) {
    if (u == "micron") return 0.001;
    if (u == "centimeter") return 10.0;
    if (u == "inch") return 25.4;
    if (u == "foot") return 304.8;
    if (u == "meter") return 1000.0;
    return 1.0;
}

std::unique_ptr<Model> ParseModel(const std::vector<uint8_t>& xml) {
    auto model = std::make_unique<Model>();
    std::unordered_map<uint32_t, std::vector<uint32_t>> groups;
    Xml x(xml.data(), xml.size());
    sv name;
    bool selfClose;
    std::vector<Attr> a;
    a.reserve(16);
    Object* cur = nullptr;
    std::vector<uint32_t>* group = nullptr;

    for (;;) {
        Xml::Kind k = x.next(name, selfClose, a);
        if (k == Xml::Eof) break;
        if (k == Xml::End) {
            if (name == "object") cur = nullptr;
            else if (name == "basematerials" || name == "colorgroup") group = nullptr;
            continue;
        }
        // Hot path first: vertices and triangles dominate large files.
        if (name == "vertex") {
            if (cur) cur->v.push_back({ParseF(FindAttr(a, "x")), ParseF(FindAttr(a, "y")), ParseF(FindAttr(a, "z"))});
        } else if (name == "triangle") {
            if (!cur) continue;
            uint32_t i1, i2, i3;
            if (!ParseU32(FindAttr(a, "v1"), i1) || !ParseU32(FindAttr(a, "v2"), i2) || !ParseU32(FindAttr(a, "v3"), i3))
                continue;
            cur->t.push_back(i1);
            cur->t.push_back(i2);
            cur->t.push_back(i3);
            uint32_t c = 0, pid, p1;
            if (ParseU32(FindAttr(a, "pid"), pid)) {
                auto g = groups.find(pid);
                if (g != groups.end()) {
                    if (!ParseU32(FindAttr(a, "p1"), p1)) p1 = 0;
                    if (p1 < g->second.size()) c = g->second[p1];
                }
            }
            cur->tc.push_back(c);
            if (c) cur->anyTriColor = true;
        } else if (name == "object") {
            uint32_t id;
            if (!ParseU32(FindAttr(a, "id"), id)) continue;
            cur = &model->objects[id];
            if (auto t = FindAttr(a, "type")) cur->render = !(*t == "support" || *t == "other");
            uint32_t pid, pindex = 0;
            if (ParseU32(FindAttr(a, "pid"), pid)) {
                ParseU32(FindAttr(a, "pindex"), pindex);
                auto g = groups.find(pid);
                if (g != groups.end() && pindex < g->second.size()) cur->color = g->second[pindex];
            }
            if (selfClose) cur = nullptr;
        } else if (name == "component") {
            if (!cur) continue;
            Component c;
            if (!ParseU32(FindAttr(a, "objectid"), c.obj)) continue;
            c.t = ParseTransform(FindAttr(a, "transform"));
            if (auto p = FindAttr(a, "path")) c.path.assign(*p);
            cur->comps.push_back(std::move(c));
        } else if (name == "item") {
            BuildItem it;
            if (!ParseU32(FindAttr(a, "objectid"), it.obj)) continue;
            if (auto pr = FindAttr(a, "printable"); pr && *pr == "0") continue;
            it.t = ParseTransform(FindAttr(a, "transform"));
            if (auto p = FindAttr(a, "path")) it.path.assign(*p);
            model->build.push_back(std::move(it));
        } else if (name == "basematerials" || name == "colorgroup") {
            uint32_t id;
            group = ParseU32(FindAttr(a, "id"), id) ? &groups[id] : nullptr;
            if (selfClose) group = nullptr;
        } else if (name == "base") {
            if (group) {
                auto c = FindAttr(a, "displaycolor");
                group->push_back(c ? ParseColor(*c) : 0);
            }
        } else if (name == "color") {
            if (group) {
                auto c = FindAttr(a, "color");
                group->push_back(c ? ParseColor(*c) : 0);
            }
        } else if (name == "model") {
            if (auto u = FindAttr(a, "unit")) model->unit = UnitScale(*u);
        }
    }
    return model;
}

// Bambu Studio / OrcaSlicer project settings: which filament each object or part uses,
// the filament colours, and which parts are modifiers rather than printed solids.
struct SlicerInfo {
    std::vector<uint32_t> filamentColors;
    std::unordered_map<uint32_t, uint32_t> objExtruder;
    std::unordered_map<uint64_t, uint32_t> partExtruder;
    std::unordered_map<uint64_t, bool> partIsModifier;
    std::unordered_map<uint32_t, uint32_t> plateOfObject;  // object id -> plate id
    uint32_t plateCount = 0, firstPlate = UINT32_MAX;

    static uint64_t Key(uint32_t obj, uint32_t part) { return (uint64_t(obj) << 32) | part; }

    uint32_t colorOf(uint32_t extruder) const {
        if (extruder >= 1 && extruder <= filamentColors.size()) return filamentColors[extruder - 1];
        return 0;
    }
};

void ParseFilamentColours(const std::vector<uint8_t>& json, SlicerInfo& info) {
    sv s(reinterpret_cast<const char*>(json.data()), json.size());
    size_t k = s.find("\"filament_colour\"");
    if (k == sv::npos) return;
    size_t open = s.find('[', k), close = s.find(']', k);
    if (open == sv::npos || close == sv::npos || close < open) return;
    sv arr = s.substr(open + 1, close - open - 1);
    size_t p = 0;
    while ((p = arr.find('"', p)) != sv::npos) {
        size_t q = arr.find('"', p + 1);
        if (q == sv::npos) break;
        info.filamentColors.push_back(ParseColor(arr.substr(p + 1, q - p - 1)));
        p = q + 1;
    }
}

void ParseModelSettings(const std::vector<uint8_t>& xml, SlicerInfo& info) {
    Xml x(xml.data(), xml.size());
    sv name;
    bool selfClose;
    std::vector<Attr> a;
    int64_t obj = -1, part = -1;
    bool inPlate = false, inInstance = false;
    int64_t plate = -1;
    for (;;) {
        Xml::Kind k = x.next(name, selfClose, a);
        if (k == Xml::Eof) break;
        if (k == Xml::End) {
            if (name == "part") part = -1;
            else if (name == "object") obj = -1;
            else if (name == "plate") inPlate = false;
            else if (name == "model_instance") inInstance = false;
            continue;
        }
        uint32_t id;
        if (name == "plate" && !selfClose) {
            inPlate = true;
            plate = -1;
            info.plateCount++;
        } else if (inPlate && name == "model_instance" && !selfClose) {
            inInstance = true;
        } else if (inPlate && name == "metadata") {
            auto key = FindAttr(a, "key");
            uint32_t v;
            if (!key || !ParseU32(FindAttr(a, "value"), v)) continue;
            if (!inInstance && *key == "plater_id") {
                plate = v;
                if (v < info.firstPlate) info.firstPlate = v;
            } else if (inInstance && *key == "object_id" && plate >= 0) {
                info.plateOfObject.emplace(v, uint32_t(plate));
            }
        } else if (name == "object" && ParseU32(FindAttr(a, "id"), id)) {
            obj = id;
            if (selfClose) obj = -1;
        } else if (name == "part" && obj >= 0 && ParseU32(FindAttr(a, "id"), id)) {
            part = id;
            if (auto st = FindAttr(a, "subtype"); st && *st != "normal_part")
                info.partIsModifier[SlicerInfo::Key(uint32_t(obj), id)] = true;
            if (selfClose) part = -1;
        } else if (name == "metadata" && obj >= 0) {
            auto key = FindAttr(a, "key");
            uint32_t ext;
            if (key && *key == "extruder" && ParseU32(FindAttr(a, "value"), ext)) {
                if (part >= 0) info.partExtruder[SlicerInfo::Key(uint32_t(obj), uint32_t(part))] = ext;
                else info.objExtruder[uint32_t(obj)] = ext;
            }
        }
    }
}

std::string Lower(sv s) {
    std::string r(s);
    for (auto& c : r) {
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
        if (c == '\\') c = '/';
    }
    while (!r.empty() && r[0] == '/') r.erase(0, 1);
    return r;
}

class Flattener {
public:
    Flattener(const ZipArchive& zip, Mesh& out, const SlicerInfo& info) : zip_(zip), out_(out), info_(info) {}

    Model* get(const std::string& path) {
        std::string key = Lower(path);
        auto it = models_.find(key);
        if (it != models_.end()) return it->second.get();
        std::unique_ptr<Model> m;
        if (auto e = zip_.find(key)) {
            // One budget for all the parts together: many entries can point at the same data.
            const std::vector<uint8_t> xml = zip_.read(*e, xmlLeft_);
            xmlLeft_ -= xml.size();
            m = ParseModel(xml);
        }
        Model* raw = m.get();
        models_[key] = std::move(m);
        return raw;
    }

    void emit(Model* model, const std::string& path, uint32_t id, const Mat& t, uint32_t inherited, int depth,
              int64_t rootId) {
        spend(16);
        if (!model || depth > 32) return;
        auto it = model->objects.find(id);
        if (it == model->objects.end()) return;
        const Object& o = it->second;
        if (!o.render) return;
        uint32_t color = o.color ? o.color : inherited;

        if (!o.t.empty()) {
            spend(o.v.size() + o.t.size());
            // Checked before adding, on what the part could add: its triangles may all be invalid.
            if (o.v.size() > kMaxIndices - out_.verts.size() || o.t.size() > kMaxIndices - out_.idx.size())
                throw std::bad_alloc();
            uint32_t base = uint32_t(out_.verts.size());
            for (auto& v : o.v) out_.verts.push_back(t.apply(v));
            size_t tris = o.t.size() / 3;
            uint32_t nv = uint32_t(o.v.size());
            for (size_t i = 0; i < tris; i++) {
                uint32_t a = o.t[i * 3], b = o.t[i * 3 + 1], c = o.t[i * 3 + 2];
                if (a >= nv || b >= nv || c >= nv) continue;
                out_.idx.push_back(base + a);
                out_.idx.push_back(base + b);
                out_.idx.push_back(base + c);
                uint32_t tc = (o.anyTriColor && i < o.tc.size()) ? o.tc[i] : 0;
                out_.triColor.push_back(tc ? tc : color);
            }
        }
        for (auto& c : o.comps) {
            spend(1);
            uint32_t compColor = color;
            if (depth == 0 && rootId >= 0) {
                uint64_t key = SlicerInfo::Key(uint32_t(rootId), c.obj);
                if (info_.partIsModifier.count(key)) continue;
                auto pe = info_.partExtruder.find(key);
                if (pe != info_.partExtruder.end())
                    if (uint32_t fc = info_.colorOf(pe->second)) compColor = fc;
            }
            const std::string& cpath = c.path.empty() ? path : c.path;
            emit(c.path.empty() ? model : get(c.path), cpath, c.obj, Then(c.t, t), compColor, depth + 1, rootId);
        }
    }

private:
    static constexpr size_t kMaxIndices = 3ull * 40'000'000;
    static constexpr uint64_t kMaxWork = 600'000'000;

    // Parts can hold parts that hold parts: a few lines of XML can ask for billions of copies.
    void spend(uint64_t n) {
        work_ += n;
        if (work_ > kMaxWork) throw std::runtime_error("it repeats its parts too many times.");
    }

    uint64_t work_ = 0;
    uint64_t xmlLeft_ = 1ull << 30;
    const ZipArchive& zip_;
    Mesh& out_;
    const SlicerInfo& info_;
    std::map<std::string, std::unique_ptr<Model>> models_;
};

std::string RootModelPath(const ZipArchive& zip) {
    if (auto rels = zip.find("_rels/.rels")) {
        auto data = zip.read(*rels, 16 << 20);
        Xml x(data.data(), data.size());
        sv name;
        bool sc;
        std::vector<Attr> a;
        while (x.next(name, sc, a) != Xml::Eof) {
            if (name != "Relationship") continue;
            auto type = FindAttr(a, "Type");
            auto target = FindAttr(a, "Target");
            if (type && target && type->size() >= 8 && type->substr(type->size() - 8) == "/3dmodel")
                return std::string(*target);
        }
    }
    return "3D/3dmodel.model";
}

}  // namespace

bool Load3mf(const uint8_t* data, size_t size, LoadedModel& out) {
    ZipArchive zip(data, size);

    SlicerInfo info;
    if (auto e = zip.find("Metadata/project_settings.config")) ParseFilamentColours(zip.read(*e, 64 << 20), info);
    if (auto e = zip.find("Metadata/model_settings.config")) ParseModelSettings(zip.read(*e, 64 << 20), info);

    Mesh& mesh = out.mesh;
    Flattener f(zip, mesh, info);
    std::string rootPath = RootModelPath(zip);
    Model* root = f.get(rootPath);
    if (root) {
        // Multi-plate projects: show the first plate, as the slicer's own thumbnail does.
        bool onePlate = info.plateCount > 1 && info.firstPlate != UINT32_MAX;
        if (onePlate) {
            bool anyOnFirst = false;
            for (auto& item : root->build) {
                auto pl = info.plateOfObject.find(item.obj);
                if (pl != info.plateOfObject.end() && pl->second == info.firstPlate) anyOnFirst = true;
            }
            onePlate = anyOnFirst;
            if (onePlate) out.note = "plate 1 of " + std::to_string(info.plateCount);
        }
        for (auto& item : root->build) {
            if (onePlate) {
                auto pl = info.plateOfObject.find(item.obj);
                if (pl != info.plateOfObject.end() && pl->second != info.firstPlate) continue;
            }
            Model* m = item.path.empty() ? root : f.get(item.path);
            const std::string& p = item.path.empty() ? rootPath : item.path;
            uint32_t color = 0;
            auto oe = info.objExtruder.find(item.obj);
            if (oe != info.objExtruder.end()) color = info.colorOf(oe->second);
            f.emit(m, p, item.obj, item.t, color, 0, int64_t(item.obj));
        }
        if (root->unit != 1.0) {
            float s = float(root->unit);
            for (auto& v : mesh.verts) v = {v.x * s, v.y * s, v.z * s};
        }
    }

    bool anyColor = false;
    for (uint32_t c : mesh.triColor)
        if (c) {
            anyColor = true;
            break;
        }
    if (!anyColor) mesh.triColor.clear();

    if (mesh.empty()) {
        // Sliced plates (.gcode.3mf) or files we cannot read: fall back to the slicer's own picture.
        const char* candidates[] = {"Metadata/thumbnail.png", "Metadata/plate_1.png", "Metadata/top_1.png",
                                    "Metadata/pick_1.png"};
        for (auto c : candidates)
            if (auto e = zip.find(c)) {
                out.embeddedPng = zip.read(*e, 64 << 20);
                break;
            }
        if (out.embeddedPng.empty())
            for (auto& e : zip.entries()) {
                std::string n = Lower(e.name);
                if (n.size() > 4 && n.compare(n.size() - 4, 4, ".png") == 0) {
                    out.embeddedPng = zip.read(e, 64 << 20);
                    break;
                }
            }
        return !out.embeddedPng.empty();
    }
    return true;
}
