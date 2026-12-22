// libFuzzer target: random mutations of model files through the readers and the renderer.
//   fuzz_load <corpus folder> -max_total_time=60 -rss_limit_mb=4096
#include "../src/core/mesh.h"
#include "../src/core/render.h"
#include "../src/core/textures.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // A heap copy of the exact size, so AddressSanitizer sees reads past either end.
    std::vector<uint8_t> in(data, data + size);
    LoadedModel m = LoadModel(in.data(), in.size());
    DecodeTextures(m.mesh);
    if (m.mesh.empty() || m.mesh.triCount() > 200000) return 0;
    RenderOptions o;
    o.width = o.height = 48;
    std::vector<uint32_t> px;
    RenderMesh(m.mesh, ComputeBounds(m.mesh), ViewParams{}, o, px);
    return 0;
}
