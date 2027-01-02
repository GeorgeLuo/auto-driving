#pragma once
#include <SDL.h>
#include <cstddef>
#include <filesystem>

namespace sim::lab {
// Display recorded evidence only. Returns on close or Escape.
void inspect(SDL_Renderer* display, const std::filesystem::path& path,
             std::size_t first, std::size_t count, const std::filesystem::path& compare,
             const std::filesystem::path& saves);
}
