#include "render/software/ray_grid.hpp"

namespace sim::software {
namespace {
int cell(double slope, int size) {
    return std::clamp(int((1+std::clamp(slope,-1.,1.))*(size/2)),0,size-1);
}
}

RayGrid::RayGrid(const std::vector<Bounds>& bounds, Vec3 origin) : bins_(6*side*side) {
    const double center[] = {origin.x,origin.y,origin.z};
    size_t entries = 0;
    for (size_t i=0;i<bounds.size();++i) {
        const auto& b = bounds[i];
        for (int face=0;face<6;++face) {
            int axis = face/2;
            double near = b.low[axis]-center[axis], far = b.high[axis]-center[axis];
            if (face%2) { std::swap(near,far); near = -near; far = -far; }
            if (far <= 0) continue;
            // Project both transverse intervals onto the face. Any interval
            // crossing the eye plane can extend out to the edge of the face.
            auto project = [&](int a, int& low, int& high) {
                double l = b.low[a]-center[a], h = b.high[a]-center[a];
                if (l > far || h < -far) return false;
                low = cell(l >= 0 ? l/far : near > 0 ? l/near : -1,side);
                high = cell(h <= 0 ? h/far : near > 0 ? h/near : 1,side);
                return true;
            };
            int x0,x1,y0,y1;
            if (!project((axis+1)%3,x0,x1) || !project((axis+2)%3,y0,y1)) continue;
            entries += (x1-x0+1)*(y1-y0+1);
            if (entries > 65536) {
                // Crowded or overlapping bounds use the scene BVH.
                bins_.clear();
                return;
            }
            for (int y=y0;y<=y1;++y) for (int x=x0;x<=x1;++x)
                bins_[(face*side+y)*side+x].push_back({i,near});
        }
    }
    for (auto& bin : bins_) std::sort(bin.begin(),bin.end(),[](Entry a, Entry b) {
        return a.depth < b.depth;
    });
}

const std::vector<RayGrid::Entry>& RayGrid::candidates(Vec3 direction, double& depth) const {
    const double d[] = {direction.x,direction.y,direction.z};
    int axis = std::abs(d[0]) > std::abs(d[1]) ? 0 : 1;
    if (std::abs(d[2]) > std::abs(d[axis])) axis = 2;
    int face = 2*axis + (d[axis] < 0);
    depth = std::abs(d[axis]);
    int x = cell(d[(axis+1)%3]/depth,side), y = cell(d[(axis+2)%3]/depth,side);
    return bins_[(face*side+y)*side+x];
}
}
