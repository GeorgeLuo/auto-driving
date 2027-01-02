#pragma once
#include "core/fields.hpp"
#include "lab/layout.hpp"
#include <filesystem>
#include <string>
#include <vector>

namespace sim::lab {
// A complete scenario: a floor, four walls and a car like that of the bundled
// maps, at the south wall and facing north. It has every required field, and an
// empty list for objects.
Json empty_room(const std::string& name, double columns = 6, double rows = 6);

// The car and its camera, without anything about the room. As a patch it gives
// any other map the same car, so it also sets what this scenario leaves out.
Json car_patch(const Json& document);

// Every field of a scenario as a Markdown table, from the limits that the
// loader checks.
std::string field_reference();

// What the catalog offers, by name.
struct CatalogObject {
    std::string name;
    Box box;
    std::size_t solids;  // separate bodies for collisions, none if the car passes through
    double low;          // the lowest of them starts here
    bool movable() const { return solids > 0 && solids <= 32; }
};
std::vector<CatalogObject> catalog_objects(const AssetCatalog& assets);

// Scenario files from any source. At most 1 MiB, as in a tape, without
// duplicate keys. The editor keeps the exact bytes that were parsed to
// check for concurrent changes before saving.
Json read_scene(const std::filesystem::path& path, std::string* source = nullptr);
std::string scene_text(const Json& document); // as written to a file
}
