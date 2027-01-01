#pragma once
#include "scene/asset.hpp"
#include <cmath>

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
    double lux = 300; // On a white surface. Only a photographic camera exposes for it.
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

// World-space solids. The map perimeter is independent of modeled walls.
// The callback borrows its solid for this invocation only.
template<class Visit>
void for_each_solid(const Map& map, Visit&& visit) {
    for (const auto& object : map.objects) {
        if (!object.asset) continue;
        const auto& asset = *object.asset;
        if (asset.collision) {
            visit(object,Solid{object.pose,*asset.collision,asset.collision_band.bottom,asset.collision_band.top});
        }
        if (asset.solids.empty()) continue;
        const auto& pose = object.pose;
        const double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
        for (const auto& local : asset.solids) {
            Vec offset = rotate(local.pose.position,c,s);
            Pose2 world{{pose.position.x+offset.x,pose.position.z+offset.z},pose.rotation+local.pose.rotation};
            visit(object,Solid{world,local.shape,local.bottom,local.top});
        }
    }
}
}
