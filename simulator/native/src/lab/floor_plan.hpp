#pragma once
#include "lab/overview.hpp"
#include "server/world.hpp"
#include <cmath>
#include <cstddef>
#include <vector>

namespace sim::lab {
// Steps are often much shorter than a pixel. Keep a point whenever the path has
// moved on by the spacing since the last one that was kept, and always the end.
template<class Points>
std::vector<Vec> thin_path(const Points& path, double spacing) {
    std::vector<Vec> kept;
    for (const Vec& p : path)
        if (kept.empty() || std::hypot(p.x-kept.back().x,p.z-kept.back().z) > spacing) kept.push_back(p);
    if (!kept.empty() && (kept.back().x != path.back().x || kept.back().z != path.back().z)) kept.push_back(path.back());
    return kept;
}

// One drive on the plan. The first one is drawn as a wide band, so that a
// second drive along the same way stays visible on top.
struct PlanDrive {
    Tone tone;
    std::vector<Vec> path{};              // at spawn and after every step
    std::vector<std::size_t> contacts{};  // where in the path contact began
    VehiclePose end{};
    bool outlined = true;                 // the car at the end
};

// The part of the map to show, in map units.
struct PlanView { Vec center; double width; };
// Everything that the paths reach with space for the car around them.
PlanView plan_view(const std::vector<const std::vector<Vec>*>& paths, double car_length, ImageSize size);

// A plan of the map at the start, with north up. Solids that the car can hit
// are bright and those that it passes under are dim. The pale outline is the
// car at spawn, the coloured ones show where each drive ended.
DecodedImage draw_floor_plan(const World& start, const std::vector<PlanDrive>& drives, PlanView view, ImageSize size);
}
