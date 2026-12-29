#include "physics/vehicle.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace sim {
static double step_yaw(double distance, double steering, double max_angle, double wheelbase) {
    if (std::abs(distance) > .001 && steering != 0 && max_angle > 0)
        return distance / wheelbase * std::tan(steering * max_angle);
    return 0;
}
static Vec vehicle_motion(Vec position, Vec direction, double distance, double steering, double max_angle,
                   double wheelbase, Vec& next_direction) {
    next_direction = direction;
    Vec travel = direction;
    double yaw = step_yaw(distance, steering, max_angle, wheelbase);
    if (yaw != 0) {
        double angle = std::atan2(direction.z, direction.x);
        // Chase measures heading atan2(x,z); in our atan2(z,x) representation
        // positive Chase steering subtracts yaw (left when facing north).
        travel = {std::cos(angle - yaw/2), std::sin(angle - yaw/2)};
        next_direction = {std::cos(angle - yaw), std::sin(angle - yaw)};
    }
    return {position.x + travel.x*distance, position.z + travel.z*distance};
}
static Vec local(Vec p, const Pose2& pose) {
    double x = p.x-pose.position.x, z = p.z-pose.position.z;
    double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
    return {x*c-z*s, x*s+z*c};
}
static double floor_height(Vec point, const RaisedFloor& floor) {
    double inset = floor.half_extent-std::max(std::abs(point.x),std::abs(point.z));
    return floor.height*std::clamp(inset/floor.bevel,0.,1.);
}

GroundContact ground_contact(VehiclePose pose, double wheelbase, const RaisedFloor& floor) {
    auto sample = [&](double offset) {
        Vec point{pose.position.x+offset*pose.direction.x,pose.position.z+offset*pose.direction.z};
        return floor_height(local(point,floor.pose),floor);
    };
    return {sample(0),std::atan2(sample(wheelbase/2)-sample(-wheelbase/2),wheelbase)};
}

// Spend wheel travel along the surface. Split the nominal horizontal sweep at
// the four outer edges, four top edges and two diagonals where bevels meet.
// Between cuts the height is linear, even when crossing the whole mat in one tick.
static double projected_distance(Vec position, Vec intended, double distance, const RaisedFloor& floor) {
    Vec start = local(position,floor.pose), end = local(intended,floor.pose);
    double outer = floor.half_extent, inner = outer-floor.bevel;
    if (std::min(start.x,end.x) >= outer || std::max(start.x,end.x) <= -outer ||
        std::min(start.z,end.z) >= outer || std::max(start.z,end.z) <= -outer)
        return distance;
    Vec delta{end.x-start.x,end.z-start.z};
    std::array<double,12> cuts{0,1};
    size_t count = 2;
    auto cut = [&](double at, double change) {
        if (change == 0) return;
        double t = at/change;
        if (t > 0 && t < 1) cuts[count++] = t;
    };
    for (double edge : {-outer,-inner,inner,outer}) {
        cut(edge-start.x,delta.x);
        cut(edge-start.z,delta.z);
    }
    cut(start.z-start.x,delta.x-delta.z);
    cut(-start.z-start.x,delta.x+delta.z);
    std::sort(cuts.begin(),cuts.begin()+count);

    double length = std::abs(distance), available = length;
    double height = floor_height(start,floor);
    for (size_t i=1;i<count;++i) {
        double t = cuts[i];
        double next = floor_height({start.x+t*delta.x,start.z+t*delta.z},floor);
        if (next != height) {
            double from = cuts[i-1]*length, span = (t-cuts[i-1])*length;
            if (available <= from) break; // Earlier slopes can leave this one out of reach.
            double surface = std::hypot(span,next-height);
            if (available <= from+surface)
                return std::copysign(from+(available-from)*span/surface,distance);
            available -= surface-span;
        }
        height = next;
    }
    return std::copysign(available,distance);
}

static double entry_fraction(Vec start, Vec end, double width, double depth) {
    double entry = -INFINITY, exit = INFINITY;
    for (auto axis : {std::array<double,3>{start.x, end.x-start.x, width/2},
                      std::array<double,3>{start.z, end.z-start.z, depth/2}}) {
        auto [a, delta, half] = axis;
        if (std::abs(delta) <= 1e-12) {
            if (a <= -half+1e-12 || a >= half-1e-12) return 1;
            continue;
        }
        double first = (-half-a)/delta, second = (half-a)/delta;
        entry = std::max(entry, std::min(first,second));
        exit = std::min(exit, std::max(first,second));
    }
    if (entry >= exit-1e-12 || exit <= 1e-12 || entry > 1) return 1;
    return std::max(0.0,entry);
}
static double contact_fraction(Vec end, Vec start, double radius, const Map& map) {
    double fraction = 1;
    for (auto axis : {std::array<double,3>{start.x, end.x, map.columns/2-radius},
                      std::array<double,3>{start.z, end.z, map.rows/2-radius}}) {
        auto [a,b,half] = axis;
        if (b < -half && b < a) fraction = std::min(fraction,(-half-a)/(b-a));
        else if (b > half && b > a) fraction = std::min(fraction,(half-a)/(b-a));
    }
    const Vec low{std::min(start.x,end.x),std::min(start.z,end.z)};
    const Vec high{std::max(start.x,end.x),std::max(start.z,end.z)};
    for (const auto& object : map.objects) {
        const auto& shape = object.asset->collision;
        if (!shape) continue;
        // Either rotated half-extent is bounded by the sum of the two
        // expanded half-extents. Reject only boxes clear of the whole sweep.
        double bound = (shape->width+shape->depth)/2 + 2*radius;
        Vec center = object.pose.position;
        if (center.x+bound < low.x || center.x-bound > high.x ||
            center.z+bound < low.z || center.z-bound > high.z) continue;
        fraction = std::min(fraction,entry_fraction(local(start,object.pose),local(end,object.pose),
                                                    shape->width+2*radius,shape->depth+2*radius));
        if (fraction <= 0) return 0;
    }
    return std::max(0.0,fraction);
}
void validate_vehicle_pose(Vec position, double radius, const Map& map) {
    // Swept contact can land a rounding unit past the exact boundary.
    if (std::abs(position.x) > map.columns/2-radius+1e-12 || std::abs(position.z) > map.rows/2-radius+1e-12)
        throw std::invalid_argument("Vehicle pose is outside the map");
    for (const auto& object : map.objects) {
        const auto& shape = object.asset->collision;
        if (!shape) continue;
        auto point = local(position,object.pose);
        if (std::abs(point.x) < shape->width/2+radius-1e-12 &&
            std::abs(point.z) < shape->depth/2+radius-1e-12)
            throw std::invalid_argument("Vehicle pose intersects obstacle " + object.id);
    }
}

StepOutcome step_vehicle_detailed(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map) {
    auto [position,direction] = pose;
    double sign = input.forward ? 1 : input.reverse ? -1 : 0;
    double distance = vehicle.speed * input.throttle * sign;
    // Idle and delayed starts have no sweep. Avoid scanning the scene.
    if (distance == 0) return {pose,distance};
    Vec next_direction;
    Vec intended = vehicle_motion(position,direction,distance,input.steering,
                                  vehicle.max_steering_angle,vehicle.wheelbase,next_direction);
    if (map.raised_floor) {
        double projected = projected_distance(position,intended,distance,*map.raised_floor);
        if (projected != distance) {
            distance = projected;
            intended = vehicle_motion(position,direction,distance,input.steering,
                                      vehicle.max_steering_angle,vehicle.wheelbase,next_direction);
        }
    }
    double swept_fraction = contact_fraction(intended,position,vehicle.radius,map);
    Vec next{position.x+(intended.x-position.x)*swept_fraction,
             position.z+(intended.z-position.z)*swept_fraction};
    double full = std::hypot(intended.x-position.x,intended.z-position.z);
    double traveled = std::hypot(next.x-position.x,next.z-position.z);
    double fraction = full > 0 ? std::min(1.0,traveled/full) : 0;
    double applied_distance = distance;
    if (fraction == 0) {
        next_direction = direction;
        applied_distance = 0;
    } else if (fraction < 1) {
        applied_distance = distance * fraction;
        vehicle_motion(position,direction,applied_distance,input.steering,
                       vehicle.max_steering_angle,vehicle.wheelbase,next_direction);
    }
    bool contact_limited = full > 0 && swept_fraction < 1;
    double yaw = step_yaw(applied_distance,input.steering,vehicle.max_steering_angle,vehicle.wheelbase);
    double yaw_delta = yaw == 0 ? 0.0 : -yaw;
    return {{next,next_direction},distance,applied_distance,yaw_delta,full > 0 ? swept_fraction : 1.0,contact_limited};
}

VehiclePose step_vehicle(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map) {
    return step_vehicle_detailed(pose,input,vehicle,map).pose;
}
}
