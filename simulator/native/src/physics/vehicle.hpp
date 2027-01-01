#pragma once
#include "scene/map.hpp"
#include <optional>
#include <stdexcept>
#include <string>

namespace sim {
struct Input {
    bool forward = false, reverse = false;
    double steering = 0, throttle = 1;
};

struct VehicleSettings {
    double speed, wheelbase, radius, max_steering_angle;
    double camera_height = 0;
};

// RC tuning uses map units, simulated seconds and normalized controls.
struct RcSettings {
    double full_speed = 2.22, reverse_ratio = .6;
    double acceleration = 5, brake_deceleration = 8, coast_deceleration = .65, drag = 1.4;
    double deadband = .06, reverse_delay_seconds = .12;
    double servo_rate = 5, servo_time_seconds = .055, lateral_acceleration = 4.5;
};

struct RcState {
    double speed = 0, servo = 0;
    int request = 0, blocked_direction = 0;
    double lag_remaining = 0, reverse_remaining = 0; // Seconds
    bool braking = false, traction_limited = false;
};

struct VehiclePose {
    Vec position, direction;
};

struct GroundContact {
    double lift, pitch_up;
};

GroundContact ground_contact(VehiclePose pose, double wheelbase, const RaisedFloor& floor);

struct StepOutcome {
    VehiclePose pose;
    double intended_distance = 0;
    double signed_distance = 0;
    double yaw_delta = 0;
    double travel_fraction = 1;
    bool contact_limited = false;
};

struct ObjectImpact;
StepOutcome step_rc(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map,
                    const RcSettings& settings, double startup_seconds, double dt, RcState& state, Input& applied,
                    ObjectImpact* impact = nullptr);

// The chassis, shell and camera cap scale with the configured vehicle radius.
// Camera height itself is an absolute height above the deck in map units.
inline constexpr double body_radius = .26, body_half_width = .17, body_half_length = .235;
// Full width to the rear tire edge (.145 + .056), then round to the bumpers.
inline constexpr double body_corner = .034, body_shell_height = .180, camera_cap = .012;

// The chassis does not fit at a pose. Names the obstacle in the way, or none
// if the car would cross the edge of the map.
struct PoseConflict : std::invalid_argument {
    std::optional<std::string> obstacle{};
    PoseConflict() : std::invalid_argument("Vehicle pose is outside the map") {}
    explicit PoseConflict(const std::string& id)
        : std::invalid_argument("Vehicle pose intersects obstacle "+id), obstacle(id) {}
};

VerticalBand body_band(VehiclePose pose, const VehicleSettings& vehicle, const Map& map);
void validate_vehicle_pose(VehiclePose pose, const VehicleSettings& vehicle, const Map& map);

// Horizontal gap in map units between a rounded chassis and a circular foot.
// Valid poses have nonnegative clearance, up to numerical tolerance.
double circle_clearance(VehiclePose pose, double car_radius, Vec center, double diameter);

// With no heading, reject only positions blocked for every orientation.
void validate_vehicle_pose(Vec position, double radius, const Map& map, Vec direction = {});
StepOutcome step_vehicle_detailed(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map,
                                  ObjectImpact* impact = nullptr, double seconds = 1);
VehiclePose step_vehicle(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map);
}
