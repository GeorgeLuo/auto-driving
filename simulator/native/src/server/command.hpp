#pragma once
#include <filesystem>

namespace sim {
int server_command(int argc, char** argv, const std::filesystem::path& default_map,
                   const std::filesystem::path& assets);
}
