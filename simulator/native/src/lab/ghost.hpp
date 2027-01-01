#pragma once
#include "sensor/profile.hpp"
#include "server/world.hpp"
#include <filesystem>
#include <optional>

namespace sim::lab {

// A recorded request can differ from what reached the vehicle adapter.
// The interchange always uses its explicit command timeline.
enum class AutomaCommands { requests, piracer_receipts };

// Offline, open-loop replay of a PiRacer drive from the configured spawn.
// Supplying a separate training directory fits RC fullSpeed and acceleration
// on its measured poses only. Returns the JSON written to OUT/summary.json.
Json run_ghost(const Json& map, const std::filesystem::path& evaluation,
               const std::filesystem::path& output, std::shared_ptr<const AssetCatalog> assets,
               const Renderer& renderer, std::optional<std::filesystem::path> training = {},
               AutomaCommands commands = AutomaCommands::requests,
               Rendering rendering = Rendering::standard);

}
