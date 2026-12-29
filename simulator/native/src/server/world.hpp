#pragma once
#include "physics/vehicle.hpp"
#include "render/renderer.hpp"
#include "scene/map_loader.hpp"
#include "sensor/camera.hpp"

namespace sim {
struct FidelitySettings {
    std::string floor_texture = "map";
    bool raised_floor = false;
    double startup_lag_ms = 0;
};

FidelitySettings read_fidelity(const Json& settings);

struct FidelityState {
    double lift = 0, pitch_up = 0; // Map units and radians relative to level.
    double lag_remaining_ms = 0, applied_speed = 0; // Signed map units per simulated second.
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
    CameraPose camera_pose() const;
    Json state() const;
    Json debug() const;
    Json fingerprint() const;
    Json input_json() const;
    Json identity() const;
    Json native_state() const;
private:
    std::optional<Configuration> pending_;
    int drive_direction_ = 0;
    double lag_remaining_ms_ = 0, applied_speed_ = 0;
    void apply_configuration(Configuration next);
    Input drive_input(double interval);
};

uint64_t monotonic_us();
std::string new_epoch();
}
