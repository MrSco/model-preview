#pragma once
#include <cmath>
#include <unordered_map>

#include "mesh.h"

// Collects the pictures a reader comes across, each one once, within limits.
class PictureList {
public:
    explicit PictureList(Mesh& m) : m_(m) {}

    // The picture's index, or -1 if it isn't one that can be shown. `data` must stay valid until then.
    int add(const uint8_t* data, size_t size) {
        if (!data || size < 16) return -1;
        auto [it, fresh] = seen_.try_emplace(data, -1);
        if (!fresh) return it->second;
        const bool png = data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G';
        const bool jpeg = data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
        if ((!png && !jpeg) || m_.images.size() >= 256 || size > kMaxBytes - bytes_) return -1;
        bytes_ += size;
        m_.images.emplace_back();
        m_.images.back().file.assign(data, data + size);
        return it->second = int(m_.images.size() - 1);
    }

    // Coordinates past this are damage. It also keeps them safe to turn into whole numbers.
    static V2 Clean(double u, double v) {
        return std::fabs(u) < 1e6 && std::fabs(v) < 1e6 ? V2{float(u), float(v)} : V2{0, 0};
    }

private:
    static constexpr size_t kMaxBytes = size_t(512) << 20;
    Mesh& m_;
    std::unordered_map<const uint8_t*, int> seen_;
    size_t bytes_ = 0;
};
