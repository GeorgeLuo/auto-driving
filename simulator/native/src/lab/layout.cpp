#include "lab/layout.hpp"
#include "physics/contact.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace sim::lab {
namespace {
constexpr double infinity = std::numeric_limits<double>::infinity();

constexpr Box nothing{{infinity,infinity,infinity},{-infinity,-infinity,-infinity}};

void include(Box& box, Vec3 p) {
    box.low = {std::min(box.low.x,p.x),std::min(box.low.y,p.y),std::min(box.low.z,p.z)};
    box.high = {std::max(box.high.x,p.x),std::max(box.high.y,p.y),std::max(box.high.z,p.z)};
}
}

// A tilted part turns about the middle of its foot, first by its roll and then
// by its pitch, before its own rotation.
Box part_box(const VisualPart& part) {
    const double cr = std::cos(part.roll), sr = std::sin(part.roll);
    const double cp = std::cos(part.pitch), sp = std::sin(part.pitch);
    const double c = std::cos(part.rotation), s = std::sin(part.rotation);
    Box box = nothing;
    auto add = [&](double x, double y, double z) {
        const double across = x*cr-y*sr, up = x*sr+y*cr;
        const Vec p = rotate({across,up*sp+z*cp},c,s);
        include(box,{part.offset.x+p.x,part.offset.y+up*cp-z*sp,part.offset.z+p.z});
    };
    if (part.mesh) {
        for (const auto& p : part.mesh->positions) add(p.x,p.y,p.z);
        return box;
    }
    for (double x : {-part.width/2,part.width/2})
        for (double y : {0.,part.height})
            for (double z : {-part.depth/2,part.depth/2}) add(x,y,z);
    return box;
}

Box object_box(const Asset& asset) {
    Box all = nothing, low = nothing;
    auto add = [&](const Box& box) {
        for (const auto& corner : {box.low,box.high}) {
            include(all,corner);
            if (box.low.y < plan_cut) include(low,corner);
        }
    };
    for (const auto& part : asset.visuals) add(part_box(part));
    auto body = [&](const Solid& solid) {
        VisualPart part;
        // An old footprint without a height reaches up forever. Only what is
        // visible then tells the height.
        const double top = std::isfinite(solid.top) ? solid.top : std::max(solid.bottom,all.high.y);
        part.offset = {solid.pose.position.x,solid.bottom,solid.pose.position.z};
        part.width = solid.shape.width;
        part.depth = solid.shape.depth;
        part.height = top-solid.bottom;
        part.rotation = solid.pose.rotation;
        add(part_box(part));
    };
    if (asset.collision) body({{{},0},*asset.collision,asset.collision_band.bottom,asset.collision_band.top});
    for (const auto& solid : asset.solids) body(solid);
    if (all.low.x > all.high.x) return {};
    if (low.low.x <= low.high.x) {
        low.high.y = all.high.y;
        return low;
    }
    return all;
}

std::array<Vec,4> Placed::corners() const {
    const auto& pose = object->pose;
    const double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
    auto at = [&](double x, double z) {
        const Vec p = rotate({x,z},c,s);
        return Vec{pose.position.x+p.x,pose.position.z+p.z};
    };
    return {at(box.low.x,box.low.z),at(box.high.x,box.low.z),at(box.high.x,box.high.z),at(box.low.x,box.high.z)};
}

std::vector<Placed> placed_objects(const Json& document, const Map& map) {
    std::vector<Placed> placed;
    std::map<const Asset*,Box> boxes; // many instances share an asset
    std::size_t next = 0;
    for (const char* list : {"obstacles","instances"}) {
        const auto found = document.at("map").find(list);
        if (found == document.at("map").end()) continue;
        for (std::size_t i=0;i<found->size();++i) {
            const auto& object = map.objects.at(next++);
            const auto [box,added] = boxes.try_emplace(object.asset.get());
            if (added) box->second = object_box(*object.asset);
            placed.push_back({&object,list,i,box->second});
        }
    }
    return placed;
}

bool overlap(const ObjectInstance& a, const ObjectInstance& b) {
    bool found = false;
    for_each_solid(a,[&](const ObjectInstance&, const Solid& first) {
        const contact::Footprint moving(first);
        const contact::Chassis shape(moving.half,moving.radius);
        const VehiclePose pose{moving.center,moving.direction};
        for_each_solid(b,[&](const ObjectInstance&, const Solid& second) {
            if (found || !intersects(first,{second.bottom,second.top})) return;
            const Vec apart = contact::delta(second.pose.position,moving.center);
            if (contact::norm(apart) > shape.reach()+std::hypot(second.shape.width,second.shape.depth)/2) return;
            found = !separated(shape,contact::Footprint(second),pose,pose,0,.001);
        });
    });
    return found;
}

std::vector<MapNote> map_notes(const Json& document, const Map& map) {
    std::vector<MapNote> notes;
    std::map<std::string,std::size_t> names;
    std::vector<std::string> outside;
    for (const auto& placed : placed_objects(document,map)) {
        const auto& name = placed.object->id;
        if (++names[name] == 2)
            notes.push_back({"names","Two objects are called "+(name.empty() ? "\"\"" : name)+". A patch cannot tell them apart"});
        const auto corners = placed.corners();
        auto beyond = [&](double edge, auto coordinate) {
            return std::all_of(corners.begin(),corners.end(),[&](Vec p) { return coordinate(p) > edge+1e-9; });
        };
        if (beyond(map.columns/2,[](Vec p) { return p.x; }) || beyond(map.columns/2,[](Vec p) { return -p.x; }) ||
            beyond(map.rows/2,[](Vec p) { return p.z; }) || beyond(map.rows/2,[](Vec p) { return -p.z; }))
            outside.push_back(name);
    }
    if (!outside.empty()) {
        std::string text = outside[0];
        for (std::size_t i=1;i<std::min<std::size_t>(outside.size(),4);++i) text += ", "+outside[i];
        if (outside.size() > 4) text += " and "+std::to_string(outside.size()-4)+" more";
        notes.push_back({"outside",text+(outside.size() == 1 ? " lies" : " lie")+" outside the room, where the car cannot go"});
    }
    return notes;
}
}
