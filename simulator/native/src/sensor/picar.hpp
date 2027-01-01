#pragma once
#include "core/image.hpp"
#include <cstdint>

namespace sim {
// One simulated exposure. Lux is the light falling on a white surface. It
// limits how far the camera can brighten a dim room. The seed identifies the
// exposure, so repeating it repeats its noise.
struct Exposure {
    double lux = 300;
    double vignette = 0;
    uint64_t seed = 0;
};

// The PiCar's indoor camera, from linear scene light (1 is reference white)
// to display RGB. Each call is independent. The same light and exposure give
// the same bytes whatever was captured before.
std::vector<unsigned char> develop_picar(const LinearRgbImage& light, const Exposure& exposure);
}
