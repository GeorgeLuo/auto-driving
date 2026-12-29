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

// RC substeps can be much shorter than the ideal model's .001 steering
// cutoff. Integrate curvature even at crawl speeds, keeping the same Chase
// sign, floor projection and swept contacts as the ideal bicycle.
StepOutcome rc_sweep(VehiclePose pose, const Map& map, double radius, double distance, double curvature) {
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
    double fraction = contact_fraction(end,pose.position,radius,map);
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
            auto sweep = rc_sweep(total.pose,map,vehicle.radius,distance,curvature);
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
