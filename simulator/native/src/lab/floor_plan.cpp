#include "lab/floor_plan.hpp"
#include "lab/clearance.hpp"
#include "lab/plan_drawing.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace sim::lab {
namespace {
constexpr Tone outside{10,10,10}, ground{36,36,36}, pad{58,54,44}, overhead{56,56,56}, solid{122,122,122};
using Path = std::vector<Vec>;

Path visible(const PlanDrawing& plan, const Path& path) {
    auto points = thin_path(path,.75/plan.scale());
    for (auto& p : points) p = plan.place(p);
    return points;
}
}

PlanView plan_view(const std::vector<const Path*>& paths, double car_length, ImageSize size) {
    Vec low = paths.at(0)->at(0), high = low;
    for (const auto* path : paths)
        for (const auto& p : *path) {
            low = {std::min(low.x,p.x),std::min(low.z,p.z)};
            high = {std::max(high.x,p.x),std::max(high.z,p.z)};
        }
    const double space = 2*1.25*car_length, aspect = double(size.width)/size.height;
    return {{(low.x+high.x)/2,(low.z+high.z)/2},
            std::max({6*car_length,high.x-low.x+space,(high.z-low.z+space)*aspect})};
}

DecodedImage draw_floor_plan(const World& start, const std::vector<PlanDrive>& drives, PlanView view, ImageSize size) {
    if (!(view.width > 0) || !std::isfinite(view.width)) throw std::invalid_argument("A floor plan needs a width");
    PlanDrawing plan(view,size,outside);
    const auto& map = *start.configuration.map;
    plan.box({},map.columns,map.rows,ground);
    if (const auto& raised = map.raised_floor) plan.box(raised->pose,2*raised->half_extent,2*raised->half_extent,pad);
    for (bool blocking : {false,true})
        footprints(start,[&](const Pose2& pose, const CollisionBox& shape, bool blocks) {
            if (blocks != blocking) return;
            const auto tone = blocks ? solid : overhead;
            if (shape.circular) plan.disc(plan.place(pose.position),shape.width*plan.scale()/2,tone);
            else plan.box(pose,shape.width,shape.depth,tone);
        });

    const double scale = body_scale(start);
    for (const auto& line : plan.car(start.pose,scale)) plan.stroke(line,1.2,tones::light,.8);
    for (std::size_t i=0;i<drives.size();++i) {
        const auto& drive = drives[i];
        plan.stroke(visible(plan,drive.path),i ? 2 : 6,drive.tone,i ? 1 : .5);
        if (drive.outlined) for (const auto& line : plan.car(drive.end,scale)) plan.stroke(line,1.4,drive.tone);
    }
    // Contacts go last, so that no other path can hide them.
    for (const auto& drive : drives)
        for (auto step : drive.contacts) {
            const auto at = plan.place(drive.path.at(step));
            plan.disc(at,4.5,outside);
            plan.disc(at,3,tones::coral);
        }
    return plan.finish();
}
}
