#pragma once
#include "render/software/bvh.hpp"

namespace sim::software {
// Bin conservative bounds by direction from a common origin (eye or
// emitter). The caller still intersects the exact geometry in each bin.
class RayGrid {
public:
    RayGrid(const std::vector<Bounds>& bounds, Vec3 origin);
    bool indexed() const { return !bins_.empty(); }

    struct Entry {
        size_t index;
        double depth;
    };
    // Forward depth and entry depths share the dominant axis of the ray.
    const std::vector<Entry>& candidates(Vec3 direction, double& depth) const;

private:
    static constexpr int side = 20;
    std::vector<std::vector<Entry>> bins_;
};
}
