#pragma once
#include <cstdint>
#include <vector>

#include "mesh.h"

struct ViewParams {
    // Orbit angles in radians. Yaw turns around the world Z axis, pitch is elevation above the XY plane.
    float yaw = -0.9f;
    float pitch = 0.52f;
    float zoom = 1.0f;
    float panX = 0.f, panY = 0.f;  // in units of the shorter image side
    bool tightFit = true;          // fit the projected model (thumbnails) instead of its bounding sphere
};

struct RenderOptions {
    int width = 256, height = 256;
    int supersample = 2;  // 1..4, per axis
    uint32_t defaultColor = 0xFF8FA8C4;
    bool outlines = true;
};

// How a view maps the model onto a w x h image: x = cx + (dot(p - center, right) - ox) * scale,
// y (down) = cy - (dot(p - center, up) - oy) * scale. Shared by the CPU and GPU renderers.
struct Camera {
    V3 center, right, up, eye;
    float scale, ox, oy, cx, cy;
};
Camera MakeCamera(const Mesh& mesh, const Bounds& bounds, const ViewParams& view, int w, int h);

// Renders into premultiplied BGRA (0xAARRGGBB in memory order B,G,R,A), top-down, width*height pixels.
// The background is transparent; composite it yourself.
void RenderMesh(const Mesh& mesh, const Bounds& bounds, const ViewParams& view, const RenderOptions& opt,
                std::vector<uint32_t>& out);

// Zoom for a sphere-fitted view (tightFit = false) that makes the model fill a w x h image
// about as fully as a tight fit, while still rotating about the model's centre.
float FitZoom(const Mesh& mesh, const Bounds& bounds, const ViewParams& view, int w, int h);

// Composites premultiplied pixels over an opaque background colour (0x00RRGGBB).
void CompositeOver(std::vector<uint32_t>& px, uint32_t background);
