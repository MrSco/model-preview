#pragma once
#include <memory>
#include <vector>

#include "../core/render.h"

// Draws a mesh with Direct3D 11, giving the same picture as RenderMesh, many times faster on large
// models. The mesh stays in graphics memory between frames.
class GpuRenderer {
public:
    // Null when there is no suitable graphics card, or the model isn't safe or sensible to draw
    // with it: use RenderMesh then. allowSoftware also accepts Windows' software Direct3D (tests).
    // May be called on any thread; the result may then be used by one thread at a time.
    static std::unique_ptr<GpuRenderer> Create(const Mesh& mesh, const Bounds& bounds, bool allowSoftware = false);
    ~GpuRenderer();

    // As RenderMesh, for the mesh given to Create. False = give up on this renderer (graphics driver
    // restarted, out of memory, or far too slow) and draw this and later frames with RenderMesh.
    bool Render(const Mesh& mesh, const ViewParams& view, const RenderOptions& opt, std::vector<uint32_t>& out);

private:
    struct Impl;
    explicit GpuRenderer(std::unique_ptr<Impl> i);
    std::unique_ptr<Impl> impl_;
};
