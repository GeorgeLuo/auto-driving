#include "physics/vehicle.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace sim {
static double step_yaw(double distance, double steering, double max_angle, double wheelbase) {
    // A short press can still swing a bumper into contact.
    if (steering == 0 || max_angle == 0) return 0;
    return distance / wheelbase * std::tan(steering * max_angle);
}
static Vec vehicle_motion(Vec position, Vec direction, double distance, double yaw, Vec& next_direction) {
    next_direction = direction;
    Vec travel = direction;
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

namespace {
constexpr double tolerance = 1e-12;

Vec delta(Vec a, Vec b) { return {a.x-b.x,a.z-b.z}; }
Vec lateral(Vec axis) { return {-axis.z,axis.x}; }
double dot(Vec a, Vec b) { return a.x*b.x+a.z*b.z; }
double norm(Vec p) { return std::sqrt(dot(p,p)); }

struct Chassis {
    Vec half; // Rectangular core in longitudinal, lateral coordinates.
    double corner, height;

    explicit Chassis(const VehicleSettings& vehicle) {
        double scale = vehicle.radius/body_radius;
        half = {(body_half_length-body_corner)*scale,(body_half_width-body_corner)*scale};
        corner = body_corner*scale;
        height = std::max(body_shell_height*scale,vehicle.camera_height+camera_cap*scale);
    }
    double reach() const { return norm(half)+corner; }
};

Vec outside(Vec p, Vec half) {
    return {p.x-std::clamp(p.x,-half.x,half.x),p.z-std::clamp(p.z,-half.z,half.z)};
}

// Projection of a rectangle's half extents on a unit separating axis.
double support(Vec half, Vec direction, Vec axis) {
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
bool separated(const Chassis& car, const Footprint& obstacle,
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

bool inside_room(const Map& map, const Chassis& car, VehiclePose a, VehiclePose b,
                 double angle, double slack) {
    double margin = car.corner + angle*angle*norm(car.half)/8 - slack;
    auto inside = [&](VehiclePose p) {
        return std::abs(p.position.x)+support(car.half,p.direction,{1,0})+margin <= map.columns/2 &&
               std::abs(p.position.z)+support(car.half,p.direction,{0,1})+margin <= map.rows/2;
    };
    return inside(a) && inside(b);
}

// Bound the floor under a center or axle throughout an interval. The pad
// height decreases monotonically with max(|x|,|z|) in its local frame.
VerticalBand heights(Vec a, Vec b, double deviation, const RaisedFloor& floor) {
    a = local(a,floor.pose);
    b = local(b,floor.pose);
    auto nearest = [](double x, double y) {
        return x*y <= 0 ? 0. : std::min(std::abs(x),std::abs(y));
    };
    double far = std::max({std::abs(a.x),std::abs(a.z),std::abs(b.x),std::abs(b.z)})+deviation;
    double near = std::max(nearest(a.x,b.x),nearest(a.z,b.z))-deviation;
    return {floor_height({far,0},floor),floor_height({std::max(0.,near),0},floor)};
}

VerticalBand swept_band(const Chassis& car, double wheelbase, const RaisedFloor& floor,
                        VehiclePose a, VehiclePose b, double angle) {
    auto lift = heights(a.position,b.position,0,floor);
    auto axle = [&](double offset) {
        auto point = [&](VehiclePose p) {
            return Vec{p.position.x+offset*p.direction.x,p.position.z+offset*p.direction.z};
        };
        return heights(point(a),point(b),std::abs(offset)*angle*angle/8,floor);
    };
    auto front = axle(wheelbase/2), back = axle(-wheelbase/2);
    double rise = std::max(front.top-back.bottom,back.top-front.bottom);
    // Bound the ends by half length times |sin(pitch)|. Do not lower
    // the camera cap as the deck pitches, its height is relative to lift.
    double extra = (car.half.x+car.corner)*rise/std::hypot(wheelbase,rise);
    return {std::max(0.,lift.bottom-extra),lift.top+car.height+extra};
}

bool clears(const Chassis& car, const VehicleSettings& vehicle, const Map& map,
            const Solid& solid, const Footprint& obstacle, VehiclePose a, VehiclePose b,
            double angle, double slack) {
    if (!map.raised_floor && !intersects(solid,{0,car.height})) return true;
    if (separated(car,obstacle,a,b,angle,slack)) return true;
    if (!map.raised_floor || (solid.bottom < car.height && solid.top > map.raised_floor->height))
        return false;
    auto band = swept_band(car,vehicle.wheelbase,*map.raised_floor,a,b,angle);
    return !intersects(solid,{band.bottom+slack,band.top-slack});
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

double contact_fraction(Vec end, VehiclePose pose, const VehicleSettings& vehicle, double turn, const Map& map) {
    Chassis car(vehicle);
    double reach = car.reach();
    Vec start = pose.position, travel = delta(end,start);
    Sweep sweep{pose,travel,turn,norm(travel)+reach*std::abs(turn)};
    Vec low{std::min(start.x,end.x)-reach,std::min(start.z,end.z)-reach};
    Vec high{std::max(start.x,end.x)+reach,std::max(start.z,end.z)+reach};
    double fraction = 1;
    if (low.x < -map.columns/2 || high.x > map.columns/2 || low.z < -map.rows/2 || high.z > map.rows/2) {
        fraction = sweep.first_contact([&](VehiclePose a, VehiclePose b, double angle, double slack) {
            return inside_room(map,car,a,b,angle,slack);
        });
    }
    for_each_solid(map,[&](const ObjectInstance&, const Solid& solid) {
        if (fraction == 0) return;
        const auto& shape = solid.shape;
        // Use the exact broad bounds of axis-aligned walls before any
        // rotation or interval work. Rotated boxes fit in the summed spans.
        Vec bound{shape.width/2,shape.depth/2};
        if (!shape.circular && solid.pose.rotation != 0) {
            double extent = bound.x+bound.z;
            bound = {extent,extent};
        }
        Vec c = solid.pose.position;
        if (c.x+bound.x < low.x || c.x-bound.x > high.x || c.z+bound.z < low.z || c.z-bound.z > high.z) return;
        Footprint obstacle(solid);
        double entry = sweep.first_contact([&](VehiclePose a, VehiclePose b, double angle, double slack) {
            return clears(car,vehicle,map,solid,obstacle,a,b,angle,slack);
        });
        fraction = std::min(fraction,entry);
    });
    return fraction;
}
}

VerticalBand body_band(VehiclePose pose, const VehicleSettings& vehicle, const Map& map) {
    Chassis car(vehicle);
    if (!map.raised_floor) return {0,car.height};
    return swept_band(car,vehicle.wheelbase,*map.raised_floor,pose,pose,0);
}

double circle_clearance(VehiclePose pose, double car_radius, Vec center, double diameter) {
    Chassis car(VehicleSettings{0,0,car_radius,0});
    Vec p = delta(center,pose.position);
    if (pose.direction.x == 0 && pose.direction.z == 0)
        return norm(p)-car.half.z-car.corner-diameter/2;
    return norm(outside(rotate(p,pose.direction.x,pose.direction.z),car.half))-car.corner-diameter/2;
}

void validate_vehicle_pose(VehiclePose pose, const VehicleSettings& vehicle, const Map& map) {
    Chassis car(vehicle);
    if (pose.direction.x == 0 && pose.direction.z == 0) {
        // A position-only caller can rule out overlap with the inscribed disc.
        pose.direction = {1,0};
        car.corner += car.half.z;
        car.half = {};
    }
    if (!inside_room(map,car,pose,pose,0,tolerance))
        throw std::invalid_argument("Vehicle pose is outside the map");
    for_each_solid(map,[&](const ObjectInstance& object, const Solid& solid) {
        if (!clears(car,vehicle,map,solid,Footprint(solid),pose,pose,0,tolerance))
            throw std::invalid_argument("Vehicle pose intersects obstacle " + object.id);
    });
}

void validate_vehicle_pose(Vec position, double radius, const Map& map, Vec direction) {
    validate_vehicle_pose({position,direction},{0,.46,radius,0},map);
}

StepOutcome step_vehicle_detailed(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map) {
    auto [position,direction] = pose;
    double sign = input.forward ? 1 : input.reverse ? -1 : 0;
    double distance = vehicle.speed * input.throttle * sign;
    // Idle and delayed starts have no sweep. Avoid scanning the scene.
    if (distance == 0) return {pose,distance};
    Vec next_direction;
    auto yaw_for = [&](double d) {
        return step_yaw(d,input.steering,vehicle.max_steering_angle,vehicle.wheelbase);
    };
    double yaw = yaw_for(distance);
    Vec intended = vehicle_motion(position,direction,distance,yaw,next_direction);
    if (map.raised_floor) {
        double projected = projected_distance(position,intended,distance,*map.raised_floor);
        if (projected != distance) {
            distance = projected;
            yaw = yaw_for(distance);
            intended = vehicle_motion(position,direction,distance,yaw,next_direction);
        }
    }
    double swept_fraction = contact_fraction(intended,pose,vehicle,yaw,map);
    Vec next{position.x+(intended.x-position.x)*swept_fraction,
             position.z+(intended.z-position.z)*swept_fraction};
    if (swept_fraction < 1) {
        yaw *= swept_fraction;
        next_direction = rotate(direction,std::cos(yaw),std::sin(yaw));
    }
    return {{next,next_direction},distance,distance*swept_fraction,yaw == 0 ? 0. : -yaw,
            swept_fraction,swept_fraction<1};
}

VehiclePose step_vehicle(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map) {
    return step_vehicle_detailed(pose,input,vehicle,map).pose;
}

namespace {
// Closed-form position of a first-order servo with a rate limit. Large
// deflections slew at constant rate before settling exponentially.
double servo_at(double start, double target, const RcSettings& rc, double time) {
    double error = target-start, threshold = rc.servo_rate*rc.servo_time_seconds;
    double slew = std::max(0.,(std::abs(error)-threshold)/rc.servo_rate);
    if (time < slew) return start+std::copysign(rc.servo_rate*time,error);
    if (rc.servo_time_seconds == 0) return target;
    double tail = std::min(std::abs(error),threshold)*std::exp(-(time-slew)/rc.servo_time_seconds);
    return target-std::copysign(tail,error);
}

// Integrate dv/dt = force - loss*v over one interval, returning surface
// travel. The series avoids cancellation in the integral for small losses.
double motor_travel(double& speed, double force, double loss, double dt) {
    double initial = speed, acceleration = force-loss*speed;
    double x = loss*dt;
    double response = x < 1e-5 ? dt*(1-x/2+x*x/6) : -std::expm1(-x)/loss;
    double integral = x < 1e-5 ? dt*dt*(.5-x/6+x*x/24) : (dt-response)/loss;
    speed += acceleration*response;
    return initial*dt+acceleration*integral;
}

// Use the same Chase sign, floor projection and continuous contacts as the ideal bicycle.
StepOutcome rc_sweep(VehiclePose pose, const Map& map, const VehicleSettings& vehicle, double distance, double curvature) {
    auto endpoint = [&](double travel) {
        double half = curvature*travel/2;
        auto heading = rotate(pose.direction,std::cos(half),std::sin(half));
        return Vec{pose.position.x+heading.x*travel,pose.position.z+heading.z*travel};
    };
    Vec end = endpoint(distance);
    if (map.raised_floor) {
        distance = projected_distance(pose.position,end,distance,*map.raised_floor);
        end = endpoint(distance);
    }
    double fraction = contact_fraction(end,pose,vehicle,curvature*distance,map);
    Vec next{pose.position.x+fraction*(end.x-pose.position.x),
             pose.position.z+fraction*(end.z-pose.position.z)};
    double moved = distance*fraction, turn = curvature*moved;
    Vec heading = rotate(pose.direction,std::cos(turn),std::sin(turn));
    return {{next,heading},distance,moved,-turn,fraction,fraction<1};
}

// A delay ending on the tick boundary must not produce a pulse of drive.
void wait(double& available, double& timer) {
    double rest = available-timer;
    if (std::abs(rest)<1e-12) rest = 0;
    available = std::max(0.,rest);
    timer = std::max(0.,-rest);
}
}

StepOutcome step_rc(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map,
                    const RcSettings& rc, double startup_seconds, double dt, RcState& state, Input& applied) {
    double duty = std::max(0.,input.throttle-rc.deadband)/(1-rc.deadband);
    int direction = duty>0 && rc.full_speed>0 ? int(input.forward)-int(input.reverse) : 0;
    if (state.request != direction) {
        state.request = direction;
        state.lag_remaining = direction && state.speed==0 ? startup_seconds : 0;
    }
    state.braking = state.traction_limited = false;
    StepOutcome total{pose};
    double elapsed = 0, attempted = 0, traveled = 0;
    auto servo = [&](double time) { return servo_at(state.servo,input.steering,rc,time); };
    auto stop = [&](int previous) {
        state.speed = 0;
        state.blocked_direction = -previous;
        state.reverse_remaining = rc.reverse_delay_seconds;
    };

    // Sample servo and traction along the tick, not just at its end. Since
    // |yaw rate| <= min(v*k, lateralAcceleration/v), this also bounds each
    // chord to at most 0.1 rad even for very short wheelbases.
    double max_curvature = std::tan(vehicle.max_steering_angle)/vehicle.wheelbase;
    double hz = std::max(240.,10*std::sqrt(rc.lateral_acceleration*max_curvature));
    auto advance = [&](double duration, double force, double loss) {
        int count = std::max(1,int(std::ceil(duration*hz)));
        double h = duration/count;
        for (int i=0;i<count;++i) {
            double distance = motor_travel(state.speed,force,loss,h);
            double steer = servo(elapsed+h/2);
            double curvature = std::tan(steer*vehicle.max_steering_angle)/vehicle.wheelbase;
            double speed = distance/h;
            if (std::abs(curvature)*speed*speed > rc.lateral_acceleration) {
                curvature = std::copysign(rc.lateral_acceleration/(speed*speed),curvature);
                state.traction_limited = true;
            }
            auto sweep = rc_sweep(total.pose,map,vehicle,distance,curvature);
            elapsed += h;
            total.pose = sweep.pose;
            total.intended_distance += sweep.intended_distance;
            total.signed_distance += sweep.signed_distance;
            total.yaw_delta += sweep.yaw_delta;
            attempted += std::abs(sweep.intended_distance);
            traveled += std::abs(sweep.signed_distance);
            if (sweep.contact_limited) {
                total.contact_limited = true;
                return false;
            }
        }
        return true;
    };

    // Neutral coasts. Opposite demand adds braking until the exact stop,
    // after which the ESC interlock and startup lag run in sequence.
    if (state.speed != 0 && direction*state.speed <= 0) {
        int previous = state.speed > 0 ? 1 : -1;
        state.braking = direction != 0;
        double resistance = rc.coast_deceleration+(state.braking ? duty*rc.brake_deceleration : 0);
        double linear_time = std::abs(state.speed)/resistance;
        double x = rc.drag*linear_time;
        double stop_time = x < 1e-8 ? linear_time*(1-x/2) : std::log1p(x)/rc.drag;
        bool clear = stop_time > 0 && advance(std::min(dt,stop_time),-previous*resistance,rc.drag);
        if (!clear || stop_time <= dt+1e-12) {
            stop(previous);
            if (direction) state.lag_remaining = startup_seconds;
        }
    }

    double available = std::max(0.,dt-elapsed);
    if (direction == state.blocked_direction) wait(available,state.reverse_remaining);
    else state.reverse_remaining = std::max(0.,state.reverse_remaining-available);
    wait(available,state.lag_remaining);
    applied = {false,false,servo(dt),0};
    if (direction && available > 0) {
        state.reverse_remaining = 0;
        state.blocked_direction = 0;
        applied = {direction>0,direction<0,applied.steering,duty*(available/dt)};
        elapsed = dt-available;
        // Net torque decreases linearly with motor speed (back EMF).
        // At full forward duty the steady speed is exactly rc.full_speed.
        double drive = direction > 0 ? duty : -duty*rc.reverse_ratio;
        if (!advance(available,rc.acceleration*drive,rc.acceleration/rc.full_speed)) stop(direction);
    }
    state.servo = applied.steering;
    // Repeated incremental rotations must keep the heading on the unit
    // circle, including near cardinal directions in long recorded drives.
    if (total.yaw_delta != 0) {
        auto& d = total.pose.direction;
        double norm = std::hypot(d.x,d.z);
        d = {d.x/norm,d.z/norm};
    }
    if (attempted > 0) total.travel_fraction = traveled/attempted;
    return total;
}
}
