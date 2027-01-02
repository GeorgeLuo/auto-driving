#pragma once
#include "physics/vehicle.hpp"
#include <cstddef>

namespace sim {
// The normal points from the chassis into the contacted object. Only the
// closing speed at that point, including steering, contributes to the slide.
struct ObjectImpact {
    std::size_t index = 0;
    Vec normal;
    double speed = 0;
};

inline constexpr double max_object_slide = .08;

struct ObjectPosition {
    std::size_t index;
    Vec position;
    bool latched = false;
};

struct ObjectMotionState {
    uint64_t revision = 0;
    std::vector<ObjectPosition> objects; // Profiled instances in map order.
};

ObjectMotionState initial_objects(const Map& map);

// Only a translated instance requires a new map. The old one remains valid
// for concurrent captures and independent branches taken at earlier frames.
std::shared_ptr<const Map> position_objects(const std::shared_ptr<const Map>& map,
                                           const ObjectMotionState& state);
void apply_impact(std::shared_ptr<const Map>& map, ObjectMotionState& state,
                  VehiclePose pose, const VehicleSettings& vehicle, const ObjectImpact& impact);
}
