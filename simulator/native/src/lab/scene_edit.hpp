#pragma once
#include "core/fields.hpp"
#include "lab/layout.hpp"
#include "server/world.hpp"
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sim::lab {
// A scenario document while someone edits it. Every change goes through the
// loader of the simulator. If that refuses it, nothing changes at all. The car
// may stand in an obstacle for a while, but then the scenario cannot be driven.
class SceneEdit {
public:
    enum class Panel { room, object, car, camera };

    // One value as people see it. Lengths are in map units and angles in
    // degrees, whatever the document holds.
    struct Setting {
        enum class Kind { value, columns, rows, floor, object, material, movable, tour };
        std::string label;
        Json::json_pointer at;      // in the document
        const Field* field;         // limits and meaning, as the loader checks them
        double step = 0;            // in shown units
        double scale = 1;           // shown value for a stored 1
        const char* unit = "";      // of the shown value
        const char* usual = "";     // JSON of a value that the document leaves out
        Kind kind = Kind::value;
    };
    struct Fit {
        bool fits = false;
        std::string in_the_way;     // if it does not
        double gap = 0;             // to the nearest solid if it does
        std::string nearest;
    };

    SceneEdit(Json document, std::shared_ptr<const AssetCatalog> assets);

    const Json& document() const { return now_.document; }
    const Configuration& configuration() const { return now_.configuration; }
    const std::vector<Placed>& objects() const { return now_.objects; }
    const Fit& fit() const { return now_.fit; }
    const std::vector<MapNote>& notes() const { return now_.notes; }
    const AssetCatalog& assets() const { return *assets_; }
    VehiclePose spawn() const;

    // Apply a change to a copy of the document. The steps of one gesture, such
    // as a drag, count as one change for undo until it settles.
    void change(const std::function<void(Json&)>& edit, bool gesture = false);
    void settle();
    bool undo();
    bool redo();
    bool can_undo() const { return !past_.empty(); }
    bool can_redo() const { return !future_.empty(); }
    bool modified() const { return now_.document != saved_; }
    void mark_saved() { saved_ = now_.document; }

    std::vector<Setting> settings(Panel panel, std::optional<std::size_t> object = {}) const;
    std::string text(const Setting& setting) const;    // short, with its unit
    std::string exact(const Setting& setting) const;   // to start typing from
    std::optional<std::array<int,3>> color(const Setting& setting) const;
    std::string limits(const Setting& setting) const;  // such as "0.05 to 18 U"
    std::vector<std::string> names(const Setting& setting) const; // to pick from a list, if it takes one
    void enter(const Setting& setting, const std::string& text);  // throws if it does not take this
    bool step(const Setting& setting, int direction, bool gesture = false); // false at the limit
    std::vector<std::string> facts(Panel panel, std::optional<std::size_t> object = {}) const;
    double view_across() const; // degrees from side to side of a 4:3 image

    // The object at a point of the floor, small ones first.
    std::optional<std::size_t> object_at(Vec p, double reach) const;
    std::size_t add_box(Vec near);
    std::size_t add_object(const std::string& asset, Vec near);
    std::size_t duplicate(std::size_t object);
    void remove(std::size_t object);
    void move(std::size_t object, Vec to, bool gesture);
    void turn(std::size_t object, double radians, bool gesture);
    void resize(std::size_t object, Vec center, double width, double depth, bool gesture); // a box
    void move_car(Vec to, bool gesture);
    void turn_car(double radians, bool gesture);
    const Json& entry(std::size_t object) const; // in the document

private:
    struct Scene {
        Json document;
        Configuration configuration;
        std::vector<Placed> objects;
        Fit fit;
        std::vector<MapNote> notes;
    };
    std::shared_ptr<const AssetCatalog> assets_;
    Scene now_;
    Json saved_;
    std::vector<Json> past_, future_;
    bool gesture_ = false;

    Scene load(Json document) const;
    Json value(const Setting& setting) const;
    void put(const Setting& setting, Json value, bool gesture = false);
    std::size_t add(Json entry, const char* list, Vec near);
    std::string unused_name(std::string base) const;
    static Json& entry(Json& document, const Placed& placed);
};
}
