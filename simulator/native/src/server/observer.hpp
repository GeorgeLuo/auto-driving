#pragma once
#include "server/world.hpp"

namespace sim {
// Privileged display channel. The receiver renders with its own installed
// catalog and never extrapolates, advances or acknowledges a vehicle command.
Json observer_update(const World& world, const Json& request);
World observer_world(const Json& update, const World* previous, std::shared_ptr<const AssetCatalog> assets);
}
