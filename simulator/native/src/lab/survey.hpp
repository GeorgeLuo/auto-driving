#pragma once
#include "physics/vehicle.hpp"
#include <array>
#include <bitset>
#include <cstdint>
#include <vector>

namespace sim::lab {
// Distance along a unit ray, both vectors in the footprint's local frame.
// The observer boom uses padding. A survey ray measures the surface itself.
double ray_entry(Vec origin, Vec direction, const CollisionBox& shape, double pad = 0);

// HUD-only planar observations. World +x is right and +z is down (north is -z).
class Survey {
public:
    enum class Cell : std::uint8_t { unknown, free, hit };
    struct Ray {
        Vec end;
        bool hit;
    };

    static constexpr int side = 240;
    static constexpr double resolution = .05; // World units per cell.
    static constexpr double extent = side * resolution / 2; // Grid spans [-6,6) on each axis.
    static constexpr int ray_count = 121;
    static constexpr double fov = pi / 2; // Radians.
    static constexpr double range = 3;

    // The convenience overload uses a reference chassis on level ground.
    void observe(const Map& map, VehiclePose pose);
    // With loose props, a later clear ray may replace a historical hit.
    void observe(const Map& map, VehiclePose pose, VerticalBand band, bool refresh_hits = false);
    void reset();

    // Row-major, index = row * side + column. Row zero is north.
    const auto& cells() const { return cells_; }
    uint64_t revision() const { return revision_; }
    static Vec center(int column, int row);
    Cell cell(Vec position) const;
    double free_area() const { return free_count_ * resolution * resolution; }

    // Last sample, left to right. Empty until the first observation.
    Vec origin() const { return origin_; }
    const std::vector<Ray>& fan() const { return fan_; }

private:
    using Returns = std::bitset<side * side>;
    void integrate(const Ray& ray, const Returns* current);
    void mark(int column, int row, Cell value);

    std::array<Cell, side * side> cells_{};
    int free_count_ = 0;
    uint64_t revision_ = 0;
    Vec origin_;
    std::vector<Ray> fan_;
};
}
