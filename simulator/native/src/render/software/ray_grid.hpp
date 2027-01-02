#pragma once
#include "render/software/bvh.hpp"

namespace sim::software {
// Bin conservative bounds by direction from a common origin (eye or
// emitter). The caller still intersects the exact geometry in each bin.
class RayGrid {
public:
    RayGrid(const std::vector<Bounds>& bounds, Vec3 origin);
    bool indexed() const { return !offsets_.empty(); }

    struct Entry {
        size_t index;
        double depth;
    };
    // Forward depth and entry depths share the dominant axis of the ray.
    struct Range {
        using Iterator = std::vector<Entry>::const_iterator;
        Iterator first, last;
        Iterator begin() const { return first; }
        Iterator end() const { return last; }
    };
    Range candidates(Vec3 direction, double& depth) const;

private:
    static constexpr int side = 20;
    std::vector<size_t> offsets_;
    std::vector<Entry> entries_;
};
}
