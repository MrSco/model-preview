// FBX reader, using ufbx (MIT, github.com/ufbx/ufbx), which reads binary and ASCII FBX
// without Autodesk's SDK. Shapes in their rest pose, with each material's base colour.
#include <cstring>
#include <new>
#include <stdexcept>
#include <vector>

#include "../vendor/ufbx/ufbx.h"
#include "mesh.h"

namespace {

constexpr size_t kMaxIndices = 3ull * 40'000'000;

uint8_t ToByte(double v) {
    v = v < 0 ? 0 : (v > 1 ? 1 : v);
    return uint8_t(v * 255.0 + 0.5);
}

uint32_t Argb(double r, double g, double b) {
    return 0xFF000000u | (uint32_t(ToByte(r)) << 16) | (uint32_t(ToByte(g)) << 8) | ToByte(b);
}

// A material's colour: the PBR base colour if it has one, else the classic diffuse colour.
uint32_t MaterialColor(const ufbx_material* mat) {
    if (!mat) return 0;
    if (mat->pbr.base_color.has_value) {
        const ufbx_vec4& c = mat->pbr.base_color.value_vec4;
        double f = mat->pbr.base_factor.has_value ? mat->pbr.base_factor.value_real : 1.0;
        return Argb(c.x * f, c.y * f, c.z * f);
    }
    if (mat->fbx.diffuse_color.has_value) {
        const ufbx_vec4& c = mat->fbx.diffuse_color.value_vec4;
        return Argb(c.x, c.y, c.z);
    }
    return 0;
}

}  // namespace

bool LoadFbx(const uint8_t* data, size_t size, LoadedModel& r) {
    ufbx_load_opts opts{};
    opts.target_axes = ufbx_axes_right_handed_z_up;
    opts.target_unit_meters = 0.001;  // millimetres
    opts.ignore_animation = true;
    opts.ignore_embedded = true;
    opts.load_external_files = false;
    opts.temp_allocator.memory_limit = size_t(2) << 30;
    opts.result_allocator.memory_limit = size_t(2) << 30;
    ufbx_error err;
    ufbx_scene* scene = ufbx_load_memory(data, size, &opts, &err);
    if (!scene) {
        r.error = "Could not read this FBX file.";
        return false;
    }
    struct Free {
        ufbx_scene* s;
        ~Free() { ufbx_free_scene(s); }
    } guard{scene};

    Mesh& m = r.mesh;
    bool anyColor = false;
    std::vector<uint32_t> tri;
    uint64_t work = 0;  // the same mesh can be placed by many nodes
    for (size_t ni = 0; ni < scene->nodes.count; ni++) {
        const ufbx_node* node = scene->nodes.data[ni];
        const ufbx_mesh* mesh = node->mesh;
        if (!mesh || !node->visible) continue;
        work += 16 + mesh->faces.count + mesh->num_indices;
        if (work > 600'000'000) throw std::runtime_error("it repeats its parts too many times.");
        tri.resize(mesh->max_face_triangles * 3);
        const bool vcol = mesh->vertex_color.exists;
        // Per-instance materials when the node has them, else the mesh's own.
        const ufbx_material_list& mats = node->materials.count ? node->materials : mesh->materials;
        for (size_t fi = 0; fi < mesh->faces.count; fi++) {
            const ufbx_face face = mesh->faces.data[fi];
            uint32_t nt = ufbx_triangulate_face(tri.data(), tri.size(), mesh, face);
            uint32_t faceColor = 0;
            if (mesh->face_material.count > fi) {
                uint32_t mi = mesh->face_material.data[fi];
                if (mi < mats.count) faceColor = MaterialColor(mats.data[mi]);
            }
            for (uint32_t t = 0; t < nt; t++) {
                if (m.idx.size() >= kMaxIndices) throw std::bad_alloc();
                double cr = 0, cg = 0, cb = 0;
                for (int k = 0; k < 3; k++) {
                    uint32_t ix = tri[t * 3 + k];
                    ufbx_vec3 p = ufbx_transform_position(&node->geometry_to_world,
                                                          ufbx_get_vertex_vec3(&mesh->vertex_position, ix));
                    m.idx.push_back(uint32_t(m.verts.size()));
                    m.verts.push_back({float(p.x), float(p.y), float(p.z)});
                    if (vcol) {
                        ufbx_vec4 c = ufbx_get_vertex_vec4(&mesh->vertex_color, ix);
                        cr += c.x / 3;
                        cg += c.y / 3;
                        cb += c.z / 3;
                    }
                }
                uint32_t color = vcol ? Argb(cr, cg, cb) : faceColor;
                if (color) anyColor = true;
                m.triColor.push_back(color);
            }
        }
    }
    if (!anyColor) m.triColor.clear();
    return !m.empty();
}
