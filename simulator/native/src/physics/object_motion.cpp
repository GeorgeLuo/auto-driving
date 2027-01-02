#include "physics/object_motion.hpp"
#include "physics/contact.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim {
namespace {
using namespace contact;

// Clip a rigid translation against every other solid, including other
// movable props. No chain reactions. Zero travel checks a restored pose.
double allowed(const Map& map, const ObjectInstance& object, Vec travel,
               const VehiclePose* pose = nullptr, const VehicleSettings* vehicle = nullptr) {
    double fraction = 1;
    double length = norm(travel);
    for_each_solid(object,[&](const ObjectInstance&, const Solid& part) {
        if (fraction == 0) return;
        Footprint moving(part);
        Chassis shape(moving.half,moving.radius);
        Sweep sweep{{moving.center,moving.direction},travel,0,length};
        auto clip = [&](const Sweep& path, auto clear) {
            if (fraction > 0) fraction = std::min(fraction,path.first_contact(clear));
        };
        clip(sweep,[&](VehiclePose a, VehiclePose b, double, double slack) {
            return inside_room(map,shape,a,b,0,slack);
        });
        auto block = [&](const Solid& solid) {
            if (fraction == 0 || !intersects(solid,{part.bottom,part.top})) return;
            auto delta_center = delta(solid.pose.position,moving.center);
            double bound = shape.reach()+length+(solid.shape.width+solid.shape.depth)/2;
            if (std::abs(delta_center.x) > bound || std::abs(delta_center.z) > bound) return;
            Footprint obstacle(solid);
            clip(sweep,[&](VehiclePose a, VehiclePose b, double, double slack) {
                return separated(shape,obstacle,a,b,0,slack);
            });
        };
        for_each_solid(map,[&](const ObjectInstance& other, const Solid& solid) {
            if (&other != &object) block(solid);
        });
        // Planar objects cannot climb the pad. Conservatively reserve its
        // footprint up to the top of the bevel.
        if (map.raised_floor) {
            const auto& pad = *map.raised_floor;
            block({pad.pose,{2*pad.half_extent,2*pad.half_extent},0,pad.height});
        }
        // Equivalent relative sweep, keeping the rounded car as the moving
        // body. This also catches another part of a compound object.
        if (pose && vehicle && intersects(part,body_band(*pose,*vehicle,map))) {
            Chassis car(*vehicle);
            Sweep relative{*pose,{-travel.x,-travel.z},0,length};
            clip(relative,[&](VehiclePose a, VehiclePose b, double, double slack) {
                return separated(car,moving,a,b,0,slack);
            });
        }
    });
    return fraction;
}

// Require more clearance than a slide alone can produce. Neutral commands,
// servo motion and the ESC interlock do not count as backing away.
bool clear_of(const ObjectInstance& object, VehiclePose pose, const VehicleSettings& vehicle) {
    Chassis car(vehicle);
    car.corner += max_object_slide+.01;
    bool clear = true;
    for_each_solid(object,[&](const ObjectInstance&, const Solid& part) {
        if (!separated(car,Footprint(part),pose,pose,0,0)) clear = false;
    });
    return clear;
}

double stopping_distance(double speed, const MotionProfile& profile, double radius) {
    // Inelastic normal momentum sharing with a nominal 1 kg car. Only a
    // fraction of the shared speed remains after deformation and losses.
    double u = .35*speed/(1+profile.mass_kg);
    double slide = u*u/(2*9.81*profile.friction);
    double limit = std::min(max_object_slide,.35*radius);
    return limit*slide/(limit+slide);
}
}

ObjectMotionState initial_objects(const Map& map) {
    ObjectMotionState state;
    for (std::size_t i=0;i<map.objects.size();++i) {
        const auto& profile = map.objects[i].motion;
        if (profile) state.objects.push_back({i,profile->origin});
    }
    return state;
}

std::shared_ptr<const Map> position_objects(const std::shared_ptr<const Map>& map,
                                           const ObjectMotionState& state) {
    std::shared_ptr<Map> next;
    for (const auto& entry : state.objects) {
        const auto& current = map->objects.at(entry.index);
        if (!current.motion) throw std::invalid_argument("Cannot translate a fixed object");
        if (entry.position.x == current.pose.position.x && entry.position.z == current.pose.position.z) continue;
        if (!next) next = std::make_shared<Map>(*map);
        next->objects[entry.index].pose.position = entry.position;
    }
    if (!next) return map;
    // Validate after installing the whole set. A prop may occupy another
    // prop's vacated space, even when intermediate frames were skipped.
    for (const auto& entry : state.objects) {
        const auto& object = next->objects[entry.index];
        auto origin = object.motion->origin;
        if ((origin.x != entry.position.x || origin.z != entry.position.z) && allowed(*next,object,{}) != 1)
            throw std::invalid_argument("Invalid translated position of " + object.id);
    }
    return next;
}

void apply_impact(std::shared_ptr<const Map>& map, ObjectMotionState& state,
                  VehiclePose pose, const VehicleSettings& vehicle, const ObjectImpact& impact) {
    for (auto& entry : state.objects) {
        const auto& object = map->objects[entry.index];
        if (entry.latched) {
            if (clear_of(object,pose,vehicle)) entry.latched = false;
            continue;
        }
        if (entry.index != impact.index || impact.speed < .03) continue;
        double distance = stopping_distance(impact.speed,*object.motion,vehicle.radius);
        Vec travel{impact.normal.x*distance,impact.normal.z*distance};
        double fraction = allowed(*map,object,travel,&pose,&vehicle);
        if (fraction*distance < 1e-6) continue;
        auto next = std::make_shared<Map>(*map);
        auto& position = next->objects[entry.index].pose.position;
        position.x += travel.x*fraction;
        position.z += travel.z*fraction;
        entry.position = position;
        entry.latched = true;
        map = std::move(next);
        ++state.revision;
    }
}
}
