#pragma once
#include "render/software/geometry.hpp"

namespace sim::software {
// A positive footprint is the width of one pixel on the surface, in surface
// units. The pattern is then averaged over it instead of sampled at a point.
std::array<double,3> texture_color(const Material& material, const std::array<int,3>& base,
                                   const Surface& surface, Vec3 view_ray, double brightness,
                                   double footprint = 0);
}
