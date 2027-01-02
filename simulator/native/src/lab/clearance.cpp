#include "lab/clearance.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace sim::lab {
Nearest nearest(const World& w) {
    const double scale = body_scale(w), corner = body_corner*scale;
    const Vec half{body_half_length*scale-corner,body_half_width*scale-corner};
    const Vec p = w.pose.position, d = w.pose.direction;
    std::array<Nearest,8> found;
    int count = 0;
    Nearest best;
    auto body = [&](Vec q) {
        const Vec r{q.x-p.x,q.z-p.z};
        return Vec{r.x*d.x+r.z*d.z,r.x*d.z-r.z*d.x};
    };
    auto consider = [&](Vec at, double radius = 0) {
        const Vec core{std::clamp(at.x,-half.x,half.x),std::clamp(at.z,-half.z,half.z)};
        const double distance = std::hypot(at.x-core.x,at.z-core.z);
        const Vec n = distance > 0 ? Vec{(at.x-core.x)/distance,(at.z-core.z)/distance} : Vec{};
        found[count++] = {std::max(0.,distance-radius-corner),{at.x-radius*n.x,at.z-radius*n.z},
                          {core.x+corner*n.x,core.z+corner*n.z},nullptr};
    };
    // A face meets two corners of the car almost at once. Report its middle.
    auto finish = [&](const ObjectInstance* object = nullptr) {
        const auto end = found.begin()+count;
        const auto first = std::min_element(found.begin(),end,[](const auto& a, const auto& b) { return a.gap < b.gap; });
        count = 0;
        if (first == end || first->gap >= best.gap) return;
        Nearest sum{first->gap,{},{},nullptr};
        int near = 0;
        for (auto i=found.begin();i!=end;++i) {
            if (i->gap > sum.gap+.02*scale) continue;
            sum.at = {sum.at.x+i->at.x,sum.at.z+i->at.z};
            sum.from = {sum.from.x+i->from.x,sum.from.z+i->from.z};
            ++near;
        }
        best = {sum.gap,{sum.at.x/near,sum.at.z/near},{sum.from.x/near,sum.from.z/near},object};
    };
    const auto& map = *w.configuration.map;
    std::array<Vec,4> corners;
    for (int i=0;i<4;++i) {
        const double f = i<2 ? half.x : -half.x, l = i%2 ? half.z : -half.z;
        corners[i] = {p.x+f*d.x+l*d.z,p.z+f*d.z-l*d.x};
    }
    for (double edge : {-.5,.5}) {
        for (auto q : corners) consider(body({edge*map.columns,q.z}));
        finish();
        for (auto q : corners) consider(body({q.x,edge*map.rows}));
        finish();
    }
    object_footprints(w,[&](const ObjectInstance& object, const Pose2& pose, const CollisionBox& shape, bool blocks) {
        if (!blocks) return;
        if (shape.circular) {
            consider(body(pose.position),shape.width/2);
            finish(&object);
            return;
        }
        const double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
        auto place = [&](double x, double z) {
            const Vec q = rotate({x,z},c,s);
            consider(body({pose.position.x+q.x,pose.position.z+q.z}));
        };
        const double x = shape.width/2, z = shape.depth/2;
        for (int i=0;i<4;++i) {
            place(i<2 ? x : -x,i%2 ? z : -z);
            const Vec q = rotate({corners[i].x-pose.position.x,corners[i].z-pose.position.z},c,-s);
            place(std::clamp(q.x,-x,x),std::clamp(q.z,-z,z));
        }
        finish(&object);
    });
    return best;
}
}
