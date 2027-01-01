#pragma once
#include "core/image.hpp"
#include "core/math.hpp"
#include <algorithm>
#include <cmath>

namespace sim {
// A horizontal equidistant field stops at the rim of the forward hemisphere.
// Portrait requests can include rows beyond the lens's image circle.
inline double fisheye_vertical_fov(double horizontal, ImageSize size) {
    return std::min(180.,horizontal*size.height/size.width);
}

// Rays through an image plane in camera axes (x right, y up, z forward).
// Positions are in output pixels from the top left corner, so the centre of
// the first pixel is (.5,.5). Both lenses keep the optical axis centred.
class LensRays {
public:
    LensRays(ImageSize size, double vertical_fov_degrees, double barrel_distortion, double fisheye_fov_degrees)
        : half_width_(size.width/2.), half_height_(size.height/2.),
          tangent_(std::tan(vertical_fov_degrees*pi/360)), barrel_(barrel_distortion),
          radians_(fisheye_fov_degrees*pi/180/size.width) {}

    Vec3 at(double x, double y) const {
        const double dx = x-half_width_, dy = half_height_-y;
        if (radians_ > 0) {
            // Equal steps from the centre of the image cover equal angles.
            const double radius = std::sqrt(dx*dx+dy*dy);
            if (radius < 1e-9) return {0,0,1};
            const double angle = radius*radians_;
            if (angle >= pi/2) return {}; // outside the image circle
            const double side = std::sin(angle)/radius;
            return {dx*side,dy*side,std::cos(angle)};
        }
        const double nx = dx/half_width_, ny = dy/half_height_;
        const double stretch = tangent_*(1+barrel_*(nx*nx+ny*ny));
        return {nx*stretch*half_width_/half_height_,ny*stretch,1};
    }

    // Width of one pixel at unit distance along the axis of its ray.
    double pixel(double x, double y) const {
        if (radians_ > 0) return radians_;
        const double nx = (x-half_width_)/half_width_, ny = (y-half_height_)/half_height_;
        return tangent_/half_height_*(1+2*barrel_*(nx*nx+ny*ny));
    }

private:
    double half_width_, half_height_, tangent_, barrel_, radians_;
};
}
