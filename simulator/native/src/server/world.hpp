#pragma once
#include "physics/vehicle.hpp"
#include "physics/object_motion.hpp"
#include "render/renderer.hpp"
#include "scene/map_loader.hpp"
#include "sensor/camera.hpp"
#include "sensor/picar.hpp"

namespace sim {
struct FidelitySettings {
    std::string floor_texture = "map";
    bool raised_floor = false;
    double startup_lag_ms = 0;
    std::string drive_model = "ideal";
    RcSettings rc{};
    bool object_motion = false;
};

FidelitySettings read_fidelity(const Json& settings);

struct FidelityState {
    double lift = 0, pitch_up = 0; // Map units and radians relative to level.
    double lag_remaining_ms = 0, applied_speed = 0; // Signed horizontal map units per simulated second.
    double motor_speed = 0; // Signed end-of-tick surface speed in RC, applied_speed in ideal.
};

struct Configuration {
    Json document;
    std::shared_ptr<const Map> map;
    VehicleSettings vehicle;
    Projection projection;
    std::shared_ptr<const CameraSampler> camera_sampler;
    double camera_height, fps;
    FidelitySettings fidelity{};
};

// Everything that is wrong in a scenario document, apart from a start where
// the car does not fit. Only a World also rejects that.
FieldProblems document_problems(const Json& document, const AssetCatalog& assets);
Configuration load_configuration(const Json& document, const AssetCatalog& assets);

// Display and evaluator pose, with a direction vector in the horizontal plane.
Json vehicle_pose_json(const VehiclePose& pose);

struct World {
    std::string epoch;
    Configuration configuration;
    VehiclePose pose;
    StepOutcome last_step;
    Input input;
    bool playing = true;
    uint64_t frame = 0, revision = 0, command_sequence = 0, applied_command_sequence = 0;
    double simulation_time = 0;
    std::shared_ptr<const AssetCatalog> assets;

    World(const Json& document, std::shared_ptr<const AssetCatalog> catalog);
    // Used by the offline tour and its benchmark.
    void start_tour(const Json& overrides = Json::object());
    double next_step_interval() const;
    void step();
    Json configure(const Json& patch);
    FidelityState fidelity_state() const;
    // Last tick's mean signed motor duty (direction flags and magnitude)
    // and final normalized steering servo position. Neutral has throttle zero.
    Input applied_input() const { return applied_; }
    // For an observer's local display copy only. Does not command the drive,
    // advance simulation time or restore the physical state.
    void set_display_motion(double speed, Input applied, double lag_ms = 0, double motor_speed = 0) {
        applied_speed_ = speed;
        applied_ = applied;
        display_ = DisplayMotion{lag_ms,motor_speed};
    }
    const ObjectMotionState& object_motion() const { return objects_; }
    bool tracks_objects() const { return (configuration.fidelity.object_motion && !objects_.objects.empty()) || objects_.revision != 0; }
    Json object_state() const;
    // Observer display only. Install frame and vehicle pose first.
    void set_display_objects(const Json& state);
    CameraPose camera_pose() const;
    // Light and noise of a photographic capture at this step. Repeating the
    // step repeats both, whenever and wherever the image is rendered.
    Exposure exposure() const;
    Json state() const;
    Json debug() const;
    Json fingerprint() const;
    Json input_json() const;
    Json identity() const;
    Json native_state() const;
private:
    ObjectMotionState objects_;
    std::optional<Configuration> pending_;
    Input applied_{false,false,0,0};
    struct DisplayMotion { double lag_ms, motor_speed; };
    std::optional<DisplayMotion> display_;
    RcState rc_{};
    int drive_direction_ = 0;
    double lag_remaining_ms_ = 0, applied_speed_ = 0;
    void reset_drive();
    void apply_configuration(Configuration next);
    Input drive_input(double interval);
};

uint64_t monotonic_us();
std::string new_epoch();
}
