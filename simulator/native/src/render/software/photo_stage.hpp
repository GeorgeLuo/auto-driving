#pragma once
#include "render/software/geometry.hpp"
#include "render/software/ray_grid.hpp"
#include "render/software/shadow_grid.hpp"
#include "scene/map.hpp"

namespace sim::software {
using Rgb = std::array<double,3>;

// Linear light for a display level, with 1 as white.
double linear(double level);
Rgb linear(const std::array<int,3>& color);

// Lights and occluders of one immutable map, prepared for a photograph.
// Rebuild it for every new map, as every placement in it comes from that
// map's objects.
class PhotoStage {
public:
    struct Sun {
        Vec3 direction, towards;
        double level, strength, spread;
        ShadowGrid grid;
    };
    struct Lamp {
        PointLight light;
        double strength, spread;
        RayGrid grid;
    };
    // What a point sees of its surroundings. Open is the unobstructed share
    // of its hemisphere, and bounce the light that the rest returns.
    struct Surroundings { float open = 1, bounce[3]{}; };

    PhotoStage(const std::shared_ptr<const Map>& map, const std::vector<RenderPart>& parts,
               const std::vector<Bounds>& bounds);
    bool matches(const std::shared_ptr<const Map>& map) const { return map_.lock() == map; }
    // The part with the given number does not hide the sky from itself.
    Surroundings around(Vec3 point, Vec3 normal, uint32_t self) const;

    std::vector<Sun> suns;
    std::vector<Lamp> lamps;
    double ambient = 1, ceiling = 0;
    Vec lean{}; // horizontal direction that the room is brighter in
    Rgb floor{};

    // A part as a box, for the share of the sky that it hides.
    struct Blocker {
        Vec3 center, axis[3];
        float half[3];
        float area, low[3], high[3], tint[3];
        uint32_t part;
        bool round;
    };
private:
    std::weak_ptr<const Map> map_;
    std::vector<Blocker> blockers_;
    // Blockers near each cell of a grid over the floor.
    std::vector<uint32_t> offsets_, entries_;
    int columns_ = 1, rows_ = 1;
    double cell_ = 1, left_ = 0, top_ = 0;
};
}
