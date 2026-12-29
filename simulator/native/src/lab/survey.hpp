#pragma once
#include "physics/vehicle.hpp"
#include <array>
#include <cstdint>
#include <vector>

namespace sim::lab {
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

    void observe(const Map& map, VehiclePose pose);
    void reset();

    // Row-major, index = row * side + column. Row zero is north.
    const auto& cells() const { return cells_; }
    static Vec center(int column, int row);
    Cell cell(Vec position) const;
    double free_area() const { return free_count_ * resolution * resolution; }

    // Last sample, left to right. Empty until the first observation.
    Vec origin() const { return origin_; }
    const std::vector<Ray>& fan() const { return fan_; }

private:
    void integrate(const Ray& ray);
    void mark(int column, int row, Cell value);

    std::array<Cell, side * side> cells_{};
    int free_count_ = 0;
    Vec origin_;
    std::vector<Ray> fan_;
};
}
