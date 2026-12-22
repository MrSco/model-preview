// Deliberately broken and hostile model files, built in memory. Each case must be refused or read
// quickly, in bounded memory, without touching memory it shouldn't (build with MP_ASAN to catch that).
//   hostile            list the case names
//   hostile <name>     run one case; exit code 0 = passed
//   hostile --dump <folder>   write the files out, as a starting corpus for fuzz_load
// CTest runs every case in its own process, so one crash can't hide another.
#include <windows.h>

#include <psapi.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

#include "../src/core/mesh.h"
#include "../src/core/render.h"
#include "../src/core/textures.h"

using Bytes = std::vector<uint8_t>;

namespace {

void Put(Bytes& b, const void* p, size_t n) { b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
template <class T> void Put(Bytes& b, T v) { Put(b, &v, sizeof(v)); }
void Put(Bytes& b, const std::string& s) { Put(b, s.data(), s.size()); }
Bytes Text(const std::string& s) { return Bytes(s.begin(), s.end()); }

// ---- ZIP / 3MF

struct Item {
    std::string name;
    Bytes data;             // as stored in the file
    uint16_t method = 0;    // 0 stored, 8 deflate
    int64_t claims = -1;    // uncompressed size to claim, -1 = the true stored size
};

Bytes Zip(const std::vector<Item>& items, bool wrapOffset = false) {
    Bytes z, cd;
    for (auto& it : items) {
        uint32_t off = uint32_t(z.size()), n = uint32_t(it.data.size()), size = it.claims < 0 ? n : uint32_t(it.claims);
        Put(z, 0x04034b50u); Put(z, uint16_t(20)); Put(z, uint16_t(0)); Put(z, it.method); Put(z, 0u); Put(z, 0u);
        Put(z, n); Put(z, size); Put(z, uint16_t(it.name.size())); Put(z, uint16_t(0)); Put(z, it.name);
        Put(z, it.data.data(), n);
        Put(cd, 0x02014b50u); Put(cd, 0x00140014u); Put(cd, uint16_t(0)); Put(cd, it.method); Put(cd, 0u); Put(cd, 0u);
        Put(cd, n); Put(cd, size); Put(cd, uint16_t(it.name.size())); Put(cd, uint16_t(wrapOffset ? 12 : 0));
        Put(cd, uint16_t(0)); Put(cd, 0u); Put(cd, 0u); Put(cd, wrapOffset ? 0xFFFFFFFFu : off); Put(cd, it.name);
        if (wrapOffset) { Put(cd, uint16_t(1)); Put(cd, uint16_t(8)); Put(cd, uint64_t(-16)); }
    }
    uint32_t at = uint32_t(z.size());
    Put(z, cd.data(), cd.size());
    Put(z, 0x06054b50u); Put(z, 0u); Put(z, uint16_t(items.size())); Put(z, uint16_t(items.size()));
    Put(z, uint32_t(cd.size())); Put(z, at); Put(z, uint16_t(0));
    return z;
}

const char kRels[] = "<Relationships><Relationship Target=\"/3D/3dmodel.model\" Id=\"r\" "
                     "Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/></Relationships>";
Bytes ThreeMf(const std::string& xml) { return Zip({{"_rels/.rels", Text(kRels)}, {"3D/3dmodel.model", Text(xml)}}); }

const char kTri[] = "<mesh><vertices><vertex x=\"0\" y=\"0\" z=\"0\"/><vertex x=\"9\" y=\"0\" z=\"0\"/><vertex x=\"0\" y=\"9\" "
                    "z=\"5\"/></vertices><triangles><triangle v1=\"0\" v2=\"1\" v3=\"2\"/></triangles></mesh>";

std::string Nested(const std::string& leaf, int levels, int copies) {
    std::string x = "<model unit=\"millimeter\"><resources><object id=\"1\">" + leaf + "</object>";
    for (int l = 2; l <= levels; l++) {
        x += "<object id=\"" + std::to_string(l) + "\"><components>";
        for (int c = 0; c < copies; c++) x += "<component objectid=\"" + std::to_string(l - 1) + "\"/>";
        x += "</components></object>";
    }
    return x + "</resources><build><item objectid=\"" + std::to_string(levels) + "\"/></build></model>";
}

// A deflate stream of zeros: one literal, then `runs` copies of 258 bytes. About 160:1.
Bytes Bomb(size_t runs) {
    Bytes o;
    uint64_t buf = 0;
    int n = 0;
    auto bits = [&](uint32_t v, int c) {
        buf |= uint64_t(v) << n;
        for (n += c; n >= 8; n -= 8, buf >>= 8) o.push_back(uint8_t(buf));
    };
    bits(1, 1); bits(1, 2);                // last block, fixed codes
    bits(0x0C, 8);                         // literal 0: 00110000, sent from its top bit
    for (size_t i = 0; i < runs; i++) { bits(0xA3, 8); bits(0, 5); }  // length 258 (code 285), distance 1
    bits(0, 7); bits(0, 8);
    return o;
}

// ---- GLB

Bytes Glb(std::string json, const Bytes& bin) {
    while (json.size() % 4) json += ' ';
    Bytes pad = bin, b;
    while (pad.size() % 4) pad.push_back(0);
    Put(b, std::string("glTF")); Put(b, 2u); Put(b, uint32_t(12 + 8 + json.size() + 8 + pad.size()));
    Put(b, uint32_t(json.size())); Put(b, std::string("JSON")); Put(b, json);
    Put(b, uint32_t(pad.size())); Put(b, 0x004E4942u); Put(b, pad.data(), pad.size());
    return b;
}

struct GlbSpec {
    std::string posCount = "3", posOffset = "0", viewOffset = "0", viewLength = "36", idxCount = "3", idxOffset = "0";
    std::string posView = "\"bufferView\":0,", stride, nodes = "{\"mesh\":0}", roots = "0", posType = "VEC3";
};
Bytes Triangle(const GlbSpec& s) {
    Bytes bin;
    for (float f : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, .5f}) Put(bin, f);
    for (uint16_t i : {0, 1, 2}) Put(bin, i);
    return Glb("{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[" + s.roots + "]}],\"nodes\":[" + s.nodes +
               "],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],\"buffers\":[{\"byteLength\":42}],"
               "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":" + s.viewOffset + ",\"byteLength\":" + s.viewLength + s.stride +
               "},{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],\"accessors\":[{" + s.posView + "\"byteOffset\":" +
               s.posOffset + ",\"componentType\":5126,\"type\":\"" + s.posType + "\",\"count\":" + s.posCount +
               "},{\"bufferView\":1,\"byteOffset\":" + s.idxOffset + ",\"componentType\":5123,\"type\":\"SCALAR\",\"count\":" +
               s.idxCount + "}]}", bin);
}

// ---- Pictures

uint32_t Crc(const uint8_t* p, size_t n) {
    uint32_t c = ~0u;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

void Big(Bytes& b, uint32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back(uint8_t(v >> s)); }

void Chunk(Bytes& png, const char* type, const Bytes& data) {
    Bytes c;
    Put(c, type, 4);
    Put(c, data.data(), data.size());
    Big(png, uint32_t(data.size()));
    Put(png, c.data(), c.size());
    Big(png, Crc(c.data(), c.size()));
}

// A picture of one colour, 0xAARRGGBB, that may claim another size than it has.
Bytes Png(uint32_t w, uint32_t h, uint32_t color, uint32_t claimW = 0, uint32_t claimH = 0) {
    Bytes raw, z = {0x78, 0x01}, head, png = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    for (uint32_t y = 0; y < h; y++) {
        raw.push_back(0);
        for (uint32_t x = 0; x < w; x++)
            for (int s : {16, 8, 0, 24}) raw.push_back(uint8_t(color >> s));
    }
    z.push_back(1);  // one stored block
    Put(z, uint16_t(raw.size()));
    Put(z, uint16_t(~raw.size()));
    Put(z, raw.data(), raw.size());
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) b = (b + (a = (a + v) % 65521)) % 65521;
    Big(z, b << 16 | a);
    Big(head, claimW ? claimW : w);
    Big(head, claimH ? claimH : h);
    for (uint8_t v : {8, 6, 0, 0, 0}) head.push_back(v);
    Chunk(png, "IHDR", head);
    Chunk(png, "IDAT", z);
    Chunk(png, "IEND", {});
    return png;
}

// A progressive JPEG of the largest size allowed that makes the decoder go over it again and again.
Bytes JpegScans(int scans) {
    Bytes j = {0xFF, 0xD8, 0xFF, 0xDB, 0, 67, 0};
    j.insert(j.end(), 64, 1);
    for (int v : {0xFF, 0xC2, 0, 11, 8, 0x20, 0, 0x20, 0, 1, 1, 0x11, 0}) j.push_back(uint8_t(v));
    for (int v : {0xFF, 0xC4, 0, 20, 0, 1}) j.push_back(uint8_t(v));
    j.insert(j.end(), 16, 0);
    for (int i = 0; i < scans; i++)
        for (int v : {0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 0, i ? 0x10 : 0x01, 0}) j.push_back(uint8_t(v));
    j.push_back(0xFF);
    j.push_back(0xD9);
    return j;
}

std::string Base64(const Bytes& b) {
    const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < b.size(); i += 3) {
        uint32_t v = 0;
        for (size_t k = 0; k < 3; k++) v = v << 8 | (i + k < b.size() ? b[i + k] : 0);
        for (size_t k = 0; k < 4; k++) o += i + k > b.size() ? '=' : abc[v >> (18 - 6 * k) & 63];
    }
    return o;
}

struct PicSpec {
    Bytes picture = Png(4, 4, 0xFFFF0000);
    float uv[6] = {0, 0, 1, 0, 0, 1};
    std::string uvCount = "3", viewLength, image = "\"bufferView\":3,\"mimeType\":\"image/png\"", material, view;
    int copies = 1;  // images, all of the same bytes unless `image` is changed
};
Bytes Pictured(const PicSpec& s) {
    Bytes bin;
    for (float f : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, .5f}) Put(bin, f);
    for (uint16_t i : {0, 1, 2, 0}) Put(bin, i);
    for (float f : s.uv) Put(bin, f);
    Put(bin, s.picture.data(), s.picture.size());
    std::string images, textures, materials, prims;
    for (int i = 0; i < s.copies; i++) {
        const std::string n = std::to_string(i), c = i ? "," : "";
        images += c + "{" + s.image + "}";
        textures += c + "{\"source\":" + n + "}";
        materials += c + "{" + s.material + "\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":" + n + s.view + "}}}";
        prims += c + "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":2},\"indices\":1,\"material\":" + n + "}";
    }
    return Glb("{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[" +
               prims + "]}],\"images\":[" + images + "],\"textures\":[" + textures + "],\"materials\":[" + materials +
               "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}],\"bufferViews\":[{\"buffer\":0,\"byteLength\":36},"
               "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":8},{\"buffer\":0,\"byteOffset\":44,\"byteLength\":24},"
               "{\"buffer\":0,\"byteOffset\":68,\"byteLength\":" + (s.viewLength.empty() ? std::to_string(s.picture.size()) : s.viewLength) +
               "}],\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"type\":\"VEC3\",\"count\":3},"
               "{\"bufferView\":1,\"componentType\":5123,\"type\":\"SCALAR\",\"count\":3},"
               "{\"bufferView\":2,\"componentType\":5126,\"type\":\"VEC2\",\"count\":" + s.uvCount + "}]}", bin);
}

Bytes FbxPicture(const Bytes& png) {
    return Text("; FBX 7.4.0 project file\nFBXHeaderExtension:  {\n FBXVersion: 7400\n}\nObjects:  {\n"
        " Geometry: 1, \"Geometry::g\", \"Mesh\" {\n  Vertices: *9 {\n   a: 0,0,0,1,0,0,0,1,0.5\n  }\n  PolygonVertexIndex: *3 {\n   a: 0,1,-3\n  }\n"
        "  LayerElementUV: 0 {\n   Name: \"uv\"\n   MappingInformationType: \"ByPolygonVertex\"\n   ReferenceInformationType: \"Direct\"\n"
        "   UV: *6 {\n    a: 0,0,1,0,0,1\n   }\n  }\n  LayerElementMaterial: 0 {\n   MappingInformationType: \"AllSame\"\n"
        "   ReferenceInformationType: \"IndexToDirect\"\n   Materials: *1 {\n    a: 0\n   }\n  }\n"
        "  Layer: 0 {\n   LayerElement:  {\n    Type: \"LayerElementUV\"\n    TypedIndex: 0\n   }\n   LayerElement:  {\n    Type: \"LayerElementMaterial\"\n    TypedIndex: 0\n   }\n  }\n }\n"
        " Model: 2, \"Model::m\", \"Mesh\" {\n }\n Material: 3, \"Material::k\", \"\" {\n  ShadingModel: \"phong\"\n }\n"
        " Texture: 4, \"Texture::t\", \"\" {\n  Type: \"TextureVideoClip\"\n  FileName: \"\\\\server\\share\\t.png\"\n }\n"
        " Video: 5, \"Video::v\", \"Clip\" {\n  Type: \"Clip\"\n  FileName: \"\\\\server\\share\\t.png\"\n" +
        (png.empty() ? std::string() : "  Content: , \"" + Base64(png) + "\"\n") + " }\n}\n"
        "Connections:  {\n C: \"OO\",2,0\n C: \"OO\",1,2\n C: \"OO\",3,2\n C: \"OP\",4,3, \"DiffuseColor\"\n C: \"OO\",5,4\n}\n");
}

// ---- STL

Bytes Stl(uint32_t tris, size_t extra, float bad = 0) {
    Bytes b(80, ' ');
    Put(b, tris);
    for (uint32_t t = 0; t < tris; t++) {
        for (float f : {0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 10.f, 0.f, 0.f, 0.f, 10.f, t == 0 && bad != 0 ? bad : 3.f}) Put(b, f);
        Put(b, uint16_t(0));
    }
    b.resize(b.size() + extra);
    return b;
}

// A compiler's object file whose bytes 80-83 happen to give a plausible triangle count.
Bytes ObjectFile(std::initializer_list<uint8_t> magic) {
    Bytes b(84 + 50 * 40 + 300);
    for (size_t i = 0; i < b.size(); i++) b[i] = uint8_t(i * 7 + i / 13);
    std::copy(magic.begin(), magic.end(), b.begin());
    uint32_t n = 40;
    std::memcpy(&b[80], &n, 4);
    return b;
}

const char kPlyFaces[] = "3 0 1 2\n";

constexpr size_t kAny = SIZE_MAX;
struct Case {
    const char* name;
    std::function<Bytes()> make;
    size_t tris;            // triangles expected; 0 = must be refused, kAny = either
    const char* format = nullptr;
    int pictures = 0;       // pictures expected to be read
};

const std::vector<Case>& Cases() {
    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    static const std::vector<Case> all = {
        // Good files: the checks must not turn these away.
        {"ok_glb", [] { return Triangle({}); }, 1, "GLB"},
        {"ok_3mf", [] { return ThreeMf(Nested(kTri, 3, 2)); }, 4, "3MF"},
        {"ok_stl", [] { return Stl(5, 0); }, 5, "STL"},
        {"ok_stl_padded", [] { return Stl(5, 100); }, 5, "STL"},
        {"ok_obj", [] { return Text("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"); }, 1, "OBJ"},
        {"ok_ply_colour", [] { return Text("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
             "property uchar red\nproperty uchar green\nproperty uchar blue\nelement face 1\nproperty list uchar int vertex_indices\n"
             "end_header\n0 0 0 255 0 0\n1 0 0 255 0 0\n0 1 0 255 0 0\n3 0 1 2\n"); }, 1, "PLY"},
        // glTF: counts and offsets pointing outside the file.
        {"glb_positions_past_end", [] { GlbSpec s; s.posCount = "4000000"; return Triangle(s); }, 0},
        {"glb_indices_past_end", [] { GlbSpec s; s.idxCount = "30000000"; return Triangle(s); }, 0},
        {"glb_index_offset_past_end", [] { GlbSpec s; s.idxOffset = "900000000"; return Triangle(s); }, 0},
        {"glb_view_past_buffer", [] { GlbSpec s; s.viewOffset = "800000000"; return Triangle(s); }, 0},
        {"glb_offset_wraps", [] { GlbSpec s; s.posOffset = "9223372036854775807"; s.viewOffset = "9223372036854775807"; return Triangle(s); }, 0},
        {"glb_stride_wraps", [] { GlbSpec s; s.stride = ",\"byteStride\":9223372036854775804"; return Triangle(s); }, 0},
        {"glb_count_without_data", [] { GlbSpec s; s.posView = ""; s.posCount = "4000000000"; return Triangle(s); }, 0},
        {"glb_scalar_positions", [] { GlbSpec s; s.posType = "SCALAR"; return Triangle(s); }, 0},
        {"glb_node_cycle", [] { GlbSpec s; s.nodes = "{\"mesh\":0,\"children\":[1]},{\"mesh\":0,\"children\":[0]}"; return Triangle(s); }, 0},
        // Pictures: when one can't be read, the shape still shows, in a flat colour.
        {"ok_glb_picture", [] { return Pictured({}); }, 1, "GLB", 1},
        {"ok_glb_picture_as_text", [] { PicSpec s; s.image = "\"uri\":\"data:image/png;base64," + Base64(s.picture) + "\""; return Pictured(s); }, 1, "GLB", 1},
        {"ok_glb_picture_shared", [] { PicSpec s; s.copies = 40; return Pictured(s); }, 40, "GLB", 1},
        {"ok_fbx_picture", [] { return FbxPicture(Png(4, 4, 0xFFFF0000)); }, 1, "FBX", 1},
        {"fbx_picture_elsewhere", [] { return FbxPicture({}); }, 1, "FBX"},
        {"fbx_picture_is_junk", [] { return FbxPicture(Text("this is not a picture at all")); }, 1, "FBX"},
        {"glb_picture_past_end", [] { PicSpec s; s.viewLength = "900000000"; return Pictured(s); }, 1},
        {"glb_picture_length_wraps", [] { PicSpec s; s.viewLength = "18446744073709551615"; return Pictured(s); }, kAny},
        {"glb_picture_on_a_server", [] { PicSpec s; s.image = "\"uri\":\"//server/share/t.png\""; return Pictured(s); }, 1},
        {"glb_picture_bad_text", [] { PicSpec s; s.image = "\"uri\":\"data:image/png;base64,iVBORw0KGgo!!!!!!!!!!!!!!!!!!\""; return Pictured(s); }, 1},
        {"glb_picture_claims_4_gigapixels", [] { PicSpec s; s.picture = Png(4, 4, 0xFFFF0000, 65000, 65000); return Pictured(s); }, 1},
        {"glb_picture_claims_no_size", [] { PicSpec s; s.picture = Png(4, 4, 0xFFFF0000, 0x80000000, 0x80000000); return Pictured(s); }, 1},
        {"glb_picture_is_junk", [] { PicSpec s; s.picture = Text("this is not a picture at all"); return Pictured(s); }, 1},
        {"glb_picture_cut_short", [] { PicSpec s; s.picture.resize(30); return Pictured(s); }, 1},
        {"glb_picture_endless_jpeg", [] { PicSpec s; s.picture = JpegScans(5000); return Pictured(s); }, 1},
        {"glb_picture_bad_coordinates", [inf, nan] {
             PicSpec s;
             const float bad[6] = {inf, nan, -inf, 3e38f, -3e38f, 1e9f};
             std::copy(bad, bad + 6, s.uv);
             return Pictured(s); }, 1, "GLB", 1},
        {"glb_picture_too_few_coordinates", [] { PicSpec s; s.uvCount = "1"; return Pictured(s); }, 1, "GLB", 1},
        {"glb_picture_coordinates_past_end", [] { PicSpec s; s.uvCount = "4000000"; return Pictured(s); }, 1},
        {"glb_picture_bad_placement", [] {
             PicSpec s;
             s.view = ",\"extensions\":{\"KHR_texture_transform\":{\"offset\":[1e38,-1e38],\"rotation\":1e30,\"scale\":[1e38,1e38]}}";
             return Pictured(s); }, 1, "GLB", 1},
        // ZIP: 64-bit offsets that wrap, sizes that lie, decompression bombs.
        {"zip_local_offset_wraps", [] { return Zip({{"3D/3dmodel.model", Text("<model/>")}}, true); }, 0},
        {"zip64_record_wraps", [] {
             Bytes z = Zip({{"3D/3dmodel.model", Text("<model/>")}}), l;
             Put(l, 0x07064b50u); Put(l, 0u); Put(l, uint64_t(-8)); Put(l, 1u);
             z.insert(z.end() - 22, l.begin(), l.end());
             return z; }, 0},
        {"zip_claims_2gb", [] { return Zip({{"3D/3dmodel.model", Bomb(1), 8, 0x7FFFFFFF}}); }, 0},
        {"zip_bomb", [] { return Zip({{"Metadata/project_settings.config", Bomb(4'000'000), 8, 100}}); }, 0},
        {"zip_bomb_shared", [] {
             // Two hundred parts, each a 100 MB bomb.
             std::string x = "<model><resources/><build>";
             std::vector<Item> items;
             for (int i = 0; i < 200; i++) {
                 std::string p = "/3D/p" + std::to_string(i) + ".model";
                 x += "<item objectid=\"1\" path=\"" + p + "\"/>";
                 items.push_back({p.substr(1), Bomb(400'000), 8, 100});
             }
             items.push_back({"3D/3dmodel.model", Text(x + "</build></model>")});
             return Zip(items); }, 0},
        // 3MF: a small file asking for billions of copies.
        {"3mf_billion_parts", [] { return ThreeMf(Nested(kTri, 30, 10)); }, 0},
        {"3mf_billion_empty_parts", [] { return ThreeMf(Nested("", 30, 10)); }, 0},
        {"3mf_vertices_without_faces", [] {
             std::string leaf = "<mesh><vertices>";
             for (int i = 0; i < 100000; i++) leaf += "<vertex/>";
             return ThreeMf(Nested(leaf + "</vertices><triangles><triangle v1=\"0\" v2=\"1\" v3=\"999999999\"/></triangles></mesh>", 4, 100)); }, 0},
        {"3mf_part_holds_itself", [] { return ThreeMf("<model><resources><object id=\"1\"><components><component objectid=\"1\"/><component objectid=\"1\"/>"
             "</components></object></resources><build><item objectid=\"1\"/></build></model>"); }, 0},
        // PLY
        {"ply_colour_on_some_vertices", [] { return Text("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
             "element vertex 1\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\n"
             "element face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n5 5 5 9 9 9\n3 1 2 3\n"); }, 1},
        {"ply_colour_after_faces", [] {
             std::string s = "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
                 "element face 5000\nproperty list uchar int vertex_indices\nelement vertex 1\nproperty float x\nproperty float y\n"
                 "property float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nend_header\n0 0 0\n1 0 0\n0 1 0\n";
             for (int i = 0; i < 5000; i++) s += kPlyFaces;
             return Text(s + "5 5 5 9 9 9\n"); }, 5000},
        {"ply_endless_empty_rows", [] { return Text("ply\nformat ascii 1.0\nelement nothing 18000000000000000000\nend_header\n"); }, 0},
        {"ply_claims_many_vertices", [] { return Text("ply\nformat binary_little_endian 1.0\nelement vertex 110000000\nproperty float x\n"
             "property float y\nproperty float z\nend_header\n12345678"); }, 0},
        // Compiler output with an .obj name, and STL files with damaged numbers.
        {"obj_is_elf", [] { return ObjectFile({0x7F, 'E', 'L', 'F'}); }, 0, ""},
        {"obj_is_coff_x64", [] { return ObjectFile({0x64, 0x86, 9, 0}); }, 0, ""},
        {"obj_is_coff_bigobj", [] { return ObjectFile({0, 0, 0xFF, 0xFF}); }, 0, ""},
        {"stl_random_bytes", [] { return ObjectFile({'x'}); }, 0, ""},
        {"stl_one_infinite_corner", [inf] { return Stl(3, 0, inf); }, 2},
        {"stl_one_nan_corner", [nan] { return Stl(3, 0, nan); }, 2},
        {"stl_huge_corner", [] { return Stl(3, 0, 3e38f); }, 2},
        {"empty", [] { return Bytes{}; }, 0},
    };
    return all;
}

int Fail(const char* why) {
    printf("FAIL: %s\n", why);
    return 1;
}

int RunMeshCache() {
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    GetTempFileNameW(dir, L"mpm", 0, path);
    Bytes b;
    Put(b, std::string("MPM1")); Put(b, (1u << 28) - 1); Put(b, (1u << 28) - 1); Put(b, 1u);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"wb") || !f) return Fail("temp file");
    fwrite(b.data(), 1, b.size(), f);
    fclose(f);
    Mesh m, good, back;
    bool read = ReadMeshFile(path, m);
    good.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    good.idx = {0, 1, 2};
    good.triColor = {0xFF112233};
    bool round = WriteMeshFile(path, good) && ReadMeshFile(path, back) && back.triColor == good.triColor && back.idx == good.idx;
    DeleteFileW(path);
    if (read) return Fail("accepted a cache file shorter than its header says");
    return round ? 0 : Fail("cache round trip");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        for (auto& c : Cases()) puts(c.name);
        puts("mesh_cache_lies");
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "--dump")) {
        for (auto& c : Cases()) {
            const Bytes b = c.make();
            if (b.size() > 100'000) continue;  // big seeds slow the fuzzer down
            FILE* f = nullptr;
            if (fopen_s(&f, (std::string(argv[2]) + "/" + c.name).c_str(), "wb") || !f) return Fail("can't write there");
            fwrite(b.data(), 1, b.size(), f);
            fclose(f);
        }
        return 0;
    }
    // A test host shouldn't stop on a crash dialog.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    // Nor may a failing case take the PC's memory with it.
    if (HANDLE job = CreateJobObjectW(nullptr, nullptr)) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        li.ProcessMemoryLimit = SIZE_T(6) << 30;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
        AssignProcessToJobObject(job, GetCurrentProcess());
    }
    const auto t0 = std::chrono::steady_clock::now();
    int rc = 2;
    if (!strcmp(argv[1], "mesh_cache_lies")) rc = RunMeshCache();
    for (auto& c : Cases()) {
        if (strcmp(c.name, argv[1])) continue;
        rc = 0;
        const Bytes in = c.make();
        LoadedModel m = LoadModel(in.data(), in.size());
        printf("%s: format=%s tris=%zu error=%s\n", c.name, m.format.c_str(), m.mesh.triCount(), m.error.c_str());
        if (c.tris != kAny && m.mesh.triCount() != c.tris) rc = Fail("wrong number of triangles");
        if (c.tris == 0 && m.error.empty()) rc = Fail("refused without a message");
        DecodeTextures(m.mesh);
        int pictures = 0;
        for (const Image& im : m.mesh.images) {
            pictures += im.levels != 0;
            if (im.levels && im.px.size() < size_t(im.w) * im.h) rc = Fail("picture smaller than it says");
        }
        if (c.tris != kAny && pictures != c.pictures) rc = Fail("wrong number of pictures");
        if (c.format && m.format != c.format) rc = Fail("taken for the wrong kind of file");
        if (!m.mesh.empty()) {
            if (!m.mesh.triColor.empty() && m.mesh.triColor.size() != m.mesh.triCount()) return Fail("colours don't match triangles");
            const bool pics = !m.mesh.images.empty();
            if (m.mesh.uv.size() != (pics ? m.mesh.verts.size() : 0) || m.mesh.triMat.size() != (pics ? m.mesh.triCount() : 0))
                return Fail("pictures don't match triangles");
            for (uint32_t t : m.mesh.triMat)
                if (t > m.mesh.materials.size()) return Fail("material out of range");
            for (uint32_t i : m.mesh.idx)
                if (i >= m.mesh.verts.size()) return Fail("index out of range");
            RenderOptions o;
            o.width = o.height = 200;
            std::vector<uint32_t> px;
            RenderMesh(m.mesh, ComputeBounds(m.mesh), ViewParams{}, o, px);
            size_t drawn = 0, red = 0;
            for (uint32_t p : px) {
                drawn += p != 0;
                red += (p >> 16 & 255) > 2 * (p & 255);
            }
            if (pictures && red < drawn / 2) rc = Fail("the red picture isn't showing");
            if (!drawn) rc = Fail("nothing drawn");
        }
    }
    if (rc == 2) return Fail("no such case");
    PROCESS_MEMORY_COUNTERS pmc{sizeof(pmc)};
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double gb = double(pmc.PeakPagefileUsage) / (1ull << 30);
    printf("%.1f s, %.2f GB peak\n", s, gb);
#ifndef __SANITIZE_ADDRESS__  // which is several times slower and hungrier
    if (gb > 4) return Fail("used too much memory");
    if (s > 15) return Fail("took too long");
#endif
    return rc;
}
