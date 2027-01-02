#pragma once
#include "physics/vehicle.hpp"
#include <algorithm>
#include <cmath>

namespace sim::contact {
constexpr double tolerance = 1e-12;

inline Vec delta(Vec a, Vec b) { return {a.x-b.x,a.z-b.z}; }
inline Vec lateral(Vec axis) { return {-axis.z,axis.x}; }
inline double dot(Vec a, Vec b) { return a.x*b.x+a.z*b.z; }
inline double norm(Vec p) { return std::sqrt(dot(p,p)); }

struct Chassis {
    Vec half; // Rectangular core in longitudinal, lateral coordinates.
    double corner, height;

    // A moving box and a moving disc are the same rounded rectangle
    // with zero corner radius and zero core extents, respectively.
    Chassis(Vec half, double radius) : half(half), corner(radius), height(0) {}
    explicit Chassis(const VehicleSettings& vehicle) {
        double scale = vehicle.radius/body_radius;
        half = {(body_half_length-body_corner)*scale,(body_half_width-body_corner)*scale};
        corner = body_corner*scale;
        height = std::max(body_shell_height*scale,vehicle.camera_height+camera_cap*scale);
    }
    double reach() const { return norm(half)+corner; }
};

inline Vec outside(Vec p, Vec half) {
    return {p.x-std::clamp(p.x,-half.x,half.x),p.z-std::clamp(p.z,-half.z,half.z)};
}

// Projection of a rectangle's half extents on a unit separating axis.
inline double support(Vec half, Vec direction, Vec axis) {
    return half.x*std::abs(dot(direction,axis))+half.z*std::abs(dot(lateral(direction),axis));
}

struct Footprint {
    Vec center, direction, half;
    double radius;

    explicit Footprint(const Solid& solid) : center(solid.pose.position) {
        const auto& shape = solid.shape;
        if (shape.circular) {
            direction = {1,0};
            half = {};
            radius = shape.width/2;
        } else {
            direction = {std::cos(solid.pose.rotation),-std::sin(solid.pose.rotation)};
            half = {shape.width/2,shape.depth/2};
            radius = 0;
        }
    }
};

// Motion within a tick (or RC substep) uses the same linear center chord
// and proportional yaw as the drive integrator. The maximum deviation of
// a rotating vertex from its endpoint chord is bounded by max|p''| / 8.
inline bool separated(const Chassis& car, const Footprint& obstacle,
                      VehiclePose a, VehiclePose b, double angle, double slack) {
    Vec u = delta(obstacle.center,a.position), v = delta(obstacle.center,b.position);
    double margin = car.corner + obstacle.radius - slack;
    auto clear = [&](Vec m, Vec n, double deviation) {
        double p = dot(u,m), q = dot(v,n);
        if (p*q < 0) return false;
        auto limit = [&](Vec direction, Vec axis) {
            return support(car.half,direction,axis)+support(obstacle.half,obstacle.direction,axis)
                   +margin+deviation;
        };
        return std::abs(p) >= limit(a.direction,m) && std::abs(q) >= limit(b.direction,n);
    };
    // Fixed axes in world space. Only the chassis corners rotate.
    double error = angle*angle*norm(car.half)/8;
    auto fixed = [&](Vec axis) { return clear(axis,axis,error); };
    if (obstacle.radius == 0 && (fixed(obstacle.direction) || fixed(lateral(obstacle.direction)))) return true;

    // The other two face normals are fixed in the chassis frame. In that
    // frame obstacle vertices both translate and rotate about the car.
    double relative = 0;
    if (angle != 0) {
        double reach = std::max(norm(u),norm(v))+norm(obstacle.half);
        relative = (2*std::abs(angle)*norm(delta(u,v))+angle*angle*reach)/8;
    }
    if (clear(a.direction,b.direction,relative) ||
        clear(lateral(a.direction),lateral(b.direction),relative)) return true;

    // A rounded corner can still clear another corner when all face
    // projections overlap. Try their closest-point normals at each end.
    auto corner = [&](Vec p, Vec direction) {
        Vec n = outside(rotate(p,direction.x,direction.z),car.half);
        if (n.x == 0 || n.z == 0) return false;
        double length = norm(n);
        if (length < margin) return false;
        return fixed(rotate({n.x/length,n.z/length},direction.x,-direction.z));
    };
    if (obstacle.radius > 0) return corner(u,a.direction) || corner(v,b.direction);
    for (double x : {-obstacle.half.x,obstacle.half.x}) {
        for (double z : {-obstacle.half.z,obstacle.half.z}) {
            Vec offset = rotate({x,z},obstacle.direction.x,-obstacle.direction.z);
            if (corner(delta(u,offset),a.direction) || corner(delta(v,offset),b.direction)) return true;
        }
    }
    return false;
}

inline bool inside_room(const Map& map, const Chassis& car, VehiclePose a, VehiclePose b,
                        double angle, double slack) {
    double margin = car.corner + angle*angle*norm(car.half)/8 - slack;
    auto inside = [&](VehiclePose p) {
        return std::abs(p.position.x)+support(car.half,p.direction,{1,0})+margin <= map.columns/2 &&
               std::abs(p.position.z)+support(car.half,p.direction,{0,1})+margin <= map.rows/2;
    };
    return inside(a) && inside(b);
}

struct Sweep {
    VehiclePose start;
    Vec travel;
    double turn, motion;

    VehiclePose at(double t) const {
        Vec p{start.position.x+travel.x*t,start.position.z+travel.z*t};
        Vec d = start.direction;
        if (turn != 0) d = rotate(d,std::cos(turn*t),std::sin(turn*t));
        return {p,d};
    }

    // Skip only intervals certified clear in their entirety. Search the
    // earlier half first so a transient strike cannot be skipped by bisection.
    template<class Clear>
    double first_contact(const Clear& clear) const {
        auto search = [&](auto&& visit, double lo, VehiclePose a, double hi, VehiclePose b) -> double {
            if (clear(a,b,(hi-lo)*turn,tolerance)) return 1;
            double mid = (lo+hi)/2;
            if ((hi-lo)*motion <= tolerance || mid == lo || mid == hi) return lo;
            if (lo == 0 && hi == 1) {
                // Repeated pressure can reach a solid within the very first
                // length tolerance. Prove that crossing directly, avoiding a
                // full subdivision on every blocked tick. Leave a roundoff
                // margin at both poses so tangency or retreat stays free.
                auto probe = at(tolerance/motion);
                if (!clear(probe,probe,0,tolerance/4) && clear(a,a,0,tolerance/4)) return 0;
            }
            auto p = at(mid);
            double hit = visit(visit,lo,a,mid,p);
            return hit < 1 ? hit : visit(visit,mid,p,hi,b);
        };
        double hit = search(search,0,start,1,at(1));
        if (hit == 1) return 1;
        if (hit*motion <= tolerance) return 0;
        // Move the numerical contact back to the exterior. This avoids
        // starting the next tick in penetration and blocking a retreat.
        auto point = at(hit);
        if (!clear(point,point,0,0)) {
            double lo = 0;
            for (int i=0;i<52 && (hit-lo)*motion > tolerance/16;++i) {
                double mid = (lo+hit)/2;
                auto p = at(mid);
                if (clear(p,p,0,0)) lo = mid;
                else hit = mid;
            }
            hit = lo;
        }
        return hit*motion <= tolerance ? 0 : hit;
    }
};
}
