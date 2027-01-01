#pragma once
#include <vector>

namespace sim {
struct ImageSize { int width, height; };

// Row-major RGB triples before sensor processing. The standard path uses
// display levels (white = 255), the photographic path linear light (white = 1).
struct LinearRgbImage {
    ImageSize size;
    std::vector<double> channels;
};
}
