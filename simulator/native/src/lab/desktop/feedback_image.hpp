#pragma once
#include "lab/images.hpp"
#include <SDL.h>
#include <filesystem>

namespace sim::lab {
// Capture the current window back buffer before present, including letterboxes.
// Dimensions are drawable pixels. Rows run top to bottom, packed RGB8.
DecodedImage feedback_pixels(SDL_Renderer* renderer);

// Lossless feedback format. The reader accepts the encoder's restricted PNG
// layout (RGB8, unfiltered rows, one IDAT, 64 MiB file limit). Both sides
// are bounded by 8192 pixels and the total area by 20,000,000 pixels.
void write_feedback_png(const std::filesystem::path& file, const DecodedImage& image);
DecodedImage read_feedback_png(const std::filesystem::path& file);
}
