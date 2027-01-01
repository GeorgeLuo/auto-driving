#pragma once
#include "server/world.hpp"
#include <limits>

namespace sim::lab {
inline double body_scale(const World& w) { return w.configuration.vehicle.radius/body_radius; }

// Every map layer, contact cue and clearance measurement takes its shapes here.
// The last argument tells whether the shape is at the height of the car.
template<class Visit>
void footprints(const World& w, Visit&& visit) {
    const auto& map = *w.configuration.map;
    const auto band = body_band(w.pose,w.configuration.vehicle,map);
    for_each_solid(map,[&](const ObjectInstance&, const Solid& solid) {
        // Furniture above the car matters to a driver. A ceiling does not.
        if (solid.bottom < band.top+1) visit(solid.pose,solid.shape,intersects(solid,band));
    });
}

// Closest points on an obstacle and on the car, forward and left of its center.
struct Nearest {
    double gap = std::numeric_limits<double>::infinity();
    Vec at, from;
};

// True horizontal gap from the rounded chassis to a footprint or the room
// edge. Two separated rectangles are always closest at a corner of one.
Nearest nearest(const World& w);
}
