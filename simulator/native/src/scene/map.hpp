#pragma once
#include "scene/asset.hpp"

namespace sim {
struct ObjectInstance {
    std::string id;
    Pose2 pose;
    std::shared_ptr<const Asset> asset;
    std::optional<std::string> material;
    std::optional<std::array<int,3>> color;
};

struct DirectionalLight {
    Vec3 direction{-.5,1,.25};
    double shadow_strength = 2.4/(.9+2.4);
    double shadow_softness = .002;
    double intensity = 1;
};

struct PointLight {
    Vec3 position;
    std::array<int,3> color{255,255,255};
    double intensity = 1;
    double range = 4; // World units, measured from position.
    double shadow_strength = 1;
    double shadow_softness = 0; // Emitter half-width in world units.
};

struct Lighting {
    std::vector<DirectionalLight> directionals{DirectionalLight{}};
    std::optional<double> ambient;
    std::vector<PointLight> points{};
    double contact_strength = 0;
};

// A square platform with the same linear bevel on every edge.
struct RaisedFloor {
    Pose2 pose;
    double half_extent, bevel, height;
};

struct Map {
    double columns, rows;
    std::vector<ObjectInstance> objects;
    Materials materials;
    std::string floor_material = "floor";
    Lighting light;
    std::optional<RaisedFloor> raised_floor{};
};
}
