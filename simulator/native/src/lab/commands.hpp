#pragma once
#include <filesystem>

namespace sim::lab {
// The standalone tools and the app use the same arguments and JSON reports.
// Only the launcher knows where to find its copy of the assets.
int replay_command(int argc, char** argv, const std::filesystem::path& assets);
int trial_command(int argc, char** argv, const std::filesystem::path& assets);
int ghost_command(int argc, char** argv, const std::filesystem::path& assets);
int lockstep_command(int argc, char** argv, const std::filesystem::path& assets);
int check_command(int argc, char** argv, const std::filesystem::path& assets);
int compare_command(int argc, char** argv, const std::filesystem::path& assets);
int map_command(int argc, char** argv, const std::filesystem::path& assets);
}
