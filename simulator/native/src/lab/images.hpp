#pragma once
#include "core/image.hpp"

namespace sim::lab {
struct DecodedImage {
    ImageSize size;
    std::vector<unsigned char> rgb;
};

// All lab readers share one bounded, strict JPEG decoder. Supplying expected
// dimensions also rejects an unexpected recording format before allocation.
DecodedImage read_jpeg(const std::vector<unsigned char>& bytes);
std::vector<unsigned char> decode_jpeg(const std::vector<unsigned char>& bytes, ImageSize expected);
}
