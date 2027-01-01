#pragma once
#include <vector>

namespace sim {
// Sensor selection and the linear-light renderer must agree on surfaces.
// PiCar v1 uses the original materials for replay and lower-cost captures.
enum class Rendering { standard, picar, picar_v1 };
inline bool photographic(Rendering mode) { return mode != Rendering::standard; }

struct ImageSize { int width, height; };

// Row-major RGB triples before sensor processing. The standard path uses
// display levels (white = 255), the photographic path linear light (white = 1).
struct LinearRgbImage {
    ImageSize size;
    std::vector<double> channels;
};
}
