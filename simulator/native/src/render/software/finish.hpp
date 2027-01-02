#pragma once
#include "render/software/geometry.hpp"

namespace sim::software {
// What a photographic pixel sees of a surface before any light reaches it.
struct Look {
    std::array<double,3> albedo; // linear, averaged over the pixel
    Vec3 tilt;                   // relief, as a change of the local normal
    double gloss = 0;            // share of a mirror reflection at grazing view
};

// Position, normal and pattern all live in the part's own frame, so a finish
// stays attached when its object moves. The floor is its own part at rest.
// Footprint is the side of a square as large as one pixel on the surface.
// Spread is how far the pixel reaches along each local axis, for joints.
Look finish(const Material& material, const std::array<int,3>& base, const VisualPart* part,
            Vec3 local, Vec3 normal, UV uv, double footprint, Vec3 spread);

// Whether a material has joints that need the spread.
bool has_joints(const Material& material);

// Mirror share of a material without evaluating its pattern.
double gloss_of(const Material& material);

// Share of light that the loose fibres of a cloth catch at its outline.
double sheen_of(const Material& material);

// Corner radius of a box. Cushions are round, rigid panels only look so.
double soft_radius(const VisualPart& part, const Material& material);
}
