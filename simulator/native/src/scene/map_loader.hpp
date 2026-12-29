#pragma once
#include "core/json.hpp"
#include "scene/map.hpp"

namespace sim {
Map load_map(const Json& map, const AssetCatalog& assets);
void apply_legacy_materials(Map& map, const Json& materials);
void set_floor_texture(Map& map, TextureKind kind);
void add_raised_floor(Map& map, Vec spawn, double heading);
}
