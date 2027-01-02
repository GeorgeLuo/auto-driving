#pragma once
#include "core/fields.hpp"
#include "scene/map.hpp"

namespace sim {
Map load_map(const Json& map, const AssetCatalog& assets);

// The same in two parts, for a whole document that reports all its problems
// together. Check the fields first, then these rules between them: how parts
// of a map go together and which objects and materials exist.
void check_map_rules(const Json& map, const AssetCatalog& assets, FieldProblems& problems);
Map read_map(const Json& map, const AssetCatalog& assets); // only after both checks
void apply_legacy_materials(Map& map, const Json& materials);
void set_floor_texture(Map& map, TextureKind kind);
void add_raised_floor(Map& map, Vec spawn, double heading);
}
