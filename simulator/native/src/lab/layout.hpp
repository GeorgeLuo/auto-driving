#pragma once
#include "core/json.hpp"
#include "scene/map.hpp"
#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace sim::lab {
struct Box { Vec3 low, high; };
Box part_box(const VisualPart& part); // in the frame of its object

// A plan of a room stops here, above any usual car. What begins higher up is
// left out, like a ceiling, unless it belongs to something below.
inline constexpr double plan_cut = 1;

// The space that an object takes up in its own frame, before its rotation,
// with everything visible and everything solid. On the floor it is the space
// below the cut, so that a wall with a ceiling on top is still only a wall.
// An object that hangs above the cut as a whole keeps its full outline.
Box object_box(const Asset& asset);

// An object together with its entry in the scenario document.
struct Placed {
    const ObjectInstance* object;
    const char* list;  // "obstacles" or "instances"
    std::size_t index;
    Box box;
    std::array<Vec,4> corners() const; // of the box on the floor, in order around it
};
std::vector<Placed> placed_objects(const Json& document, const Map& map);

// Solid parts of both objects share some space. Objects that only touch do not.
bool overlap(const ObjectInstance& a, const ObjectInstance& b);

inline bool hangs(const Box& box) { return box.low.y >= plan_cut; }

// What is probably a mistake, although the map loads.
struct MapNote { std::string code, message; };
std::vector<MapNote> map_notes(const Json& document, const Map& map);
}
