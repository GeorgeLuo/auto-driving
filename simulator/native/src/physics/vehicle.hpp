#pragma once
#include "scene/map.hpp"

namespace sim {
struct Input {
    bool forward = false, reverse = false;
    double steering = 0, throttle = 1;
};

struct VehicleSettings {
    double speed, wheelbase, radius, max_steering_angle;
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

StepOutcome step_rc(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map,
                    const RcSettings& settings, double startup_seconds, double dt, RcState& state, Input& applied);

void validate_vehicle_pose(Vec position, double radius, const Map& map);
StepOutcome step_vehicle_detailed(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map);
VehiclePose step_vehicle(VehiclePose pose, const Input& input, const VehicleSettings& vehicle, const Map& map);
}
