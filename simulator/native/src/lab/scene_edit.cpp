#include "lab/scene_edit.hpp"
#include "core/lens.hpp"
#include "lab/clearance.hpp"
#include "lab/lockstep.hpp"
#include "physics/contact.hpp"
#include "scene/scenario.hpp"
#include <algorithm>
#include <cmath>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>

namespace sim::lab {
namespace {
using Kind = SceneEdit::Setting::Kind;
constexpr std::size_t most_undo = 200, most_undo_objects = 20000; // a large map keeps fewer changes
constexpr double degrees = 180/pi;
constexpr const char* as_made = "as made";
constexpr const char* floor_looks[] = {"plain","wood","carpet"}; // of fidelity.floorTexture

// Positions that come from a pointer have no use for more digits.
double tidy(double value) { return std::round(value*1e6)/1e6; }
double wrapped(double radians) { return std::abs(radians) > pi ? std::remainder(radians,2*pi) : radians; }

std::string short_number(double value) {
    std::ostringstream text;
    text.precision(3);
    text << std::fixed << value;
    auto digits = text.str();
    digits.erase(digits.find_last_not_of('0')+1);
    if (digits.back() == '.') digits.pop_back();
    return digits == "-0" ? "0" : digits;
}

const Field& field(const FieldGroup& group, const std::string& name) {
    return *std::find_if(group.begin(),group.end(),[&](const Field& entry) { return name == entry.name; });
}

// A number as people write it, such as 5, .5 or -0.25. Whole numbers stay whole.
Json number_from(std::string text) {
    while (!text.empty() && text.back() == ' ') text.pop_back();
    if (text.empty() || text.find_first_not_of("0123456789.+-eE") != text.npos) return {};
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    double value = 0;
    if (!(in >> value) || in.peek() != std::istringstream::traits_type::eof()) return {};
    if (text.find_first_of(".eE") != text.npos || std::abs(value) > 1e15) return value;
    return value < 0 ? Json(static_cast<std::int64_t>(value)) : Json(static_cast<std::uint64_t>(value));
}

std::vector<std::string> words(const std::string& text) {
    std::istringstream in(text);
    std::vector<std::string> found;
    for (std::string word;in >> word;) found.push_back(word);
    return found;
}

// The walls of a room stay at its edge, and those along the changed side stay
// as long as the room.
void resize_room(Json& map, bool wide, double to) {
    const double from = map.at(wide ? "columns" : "rows").get<double>();
    const char *along = wide ? "x" : "z";
    map[wide ? "columns" : "rows"] = to;
    for (const char* list : {"obstacles","instances"}) {
        if (!map.contains(list)) continue;
        for (auto& object : map[list]) {
            const double at = object.at(along).get<double>();
            if (std::abs(std::abs(at)-from/2) < 1e-6) object[along] = tidy(std::copysign(to/2,at));
            if (std::abs(at) > 1e-6 || !object.value("boundary",false)) continue;
            const double turned = std::abs(std::remainder(object.at("rotationRadians").get<double>(),pi));
            const bool straight = turned < 1e-6, across = std::abs(turned-pi/2) < 1e-6;
            if (!straight && !across) continue;
            const char* side = wide == straight ? "width" : "depth";
            const double length = object.at(side).get<double>();
            if (length >= from-1e-6) object[side] = tidy(length+to-from);
        }
    }
}

std::string compass(Vec direction) {
    static constexpr const char* names[] = {"east","south east","south","south west","west","north west","north","north east"};
    return names[(int(std::lround(std::atan2(direction.z,direction.x)/(pi/4)))+8)%8];
}
}

SceneEdit::SceneEdit(Json document, std::shared_ptr<const AssetCatalog> assets)
    : assets_(std::move(assets)), now_(load(std::move(document))), saved_(now_.document) {}

SceneEdit::Scene SceneEdit::load(Json document) const {
    auto configuration = load_configuration(document,*assets_);
    auto objects = placed_objects(document,*configuration.map);
    auto notes = map_notes(document,*configuration.map);
    Fit fit;
    try {
        const auto start = spawned(document,assets_);
        const auto close = nearest(start);
        fit = {true,"",close.gap,close.object ? close.object->id : "the edge of the map"};
    } catch (const PoseConflict& conflict) {
        fit.in_the_way = conflict.obstacle ? *conflict.obstacle : "the edge of the map";
    }
    return {std::move(document),std::move(configuration),std::move(objects),std::move(fit),std::move(notes)};
}

VehiclePose SceneEdit::spawn() const {
    const auto& start = document().at("spawn");
    const double heading = start.at("headingRadians").get<double>();
    return {{start.at("x").get<double>(),start.at("z").get<double>()},{std::cos(heading),std::sin(heading)}};
}

void SceneEdit::change(const std::function<void(Json&)>& edit, bool gesture) {
    auto next = now_.document;
    edit(next);
    if (next == now_.document) return;
    auto scene = load(std::move(next));
    if (!gesture || !gesture_) {
        past_.push_back(now_.document);
        const auto keep = std::clamp<std::size_t>(most_undo_objects/(now_.objects.size()+1),1,most_undo);
        if (past_.size() > keep) past_.erase(past_.begin(),past_.end()-std::ptrdiff_t(keep));
    }
    gesture_ = gesture;
    future_.clear();
    now_ = std::move(scene);
}

void SceneEdit::settle() {
    // Something dragged away and back again is where it was.
    if (gesture_ && !past_.empty() && past_.back() == now_.document) past_.pop_back();
    gesture_ = false;
}

bool SceneEdit::undo() {
    settle();
    if (past_.empty()) return false;
    future_.push_back(now_.document);
    now_ = load(std::move(past_.back()));
    past_.pop_back();
    return true;
}

bool SceneEdit::redo() {
    settle();
    if (future_.empty()) return false;
    past_.push_back(now_.document);
    now_ = load(std::move(future_.back()));
    future_.pop_back();
    return true;
}

const Json& SceneEdit::entry(std::size_t object) const {
    const auto& placed = now_.objects.at(object);
    return document().at("map").at(placed.list).at(placed.index);
}
Json& SceneEdit::entry(Json& document, const Placed& placed) { return document["map"][placed.list][placed.index]; }

std::vector<SceneEdit::Setting> SceneEdit::settings(Panel panel, std::optional<std::size_t> object) const {
    std::vector<Setting> list;
    const auto add = [&](const char* label, const std::string& at, const FieldGroup& group, double step = 0,
                         Kind kind = Kind::value, const char* usual = nullptr) -> Setting& {
        const Json::json_pointer pointer(at);
        const auto& limits = field(group,pointer.back());
        list.push_back({label,pointer,&limits,step,1,limits.unit,usual ? usual : limits.usual ? limits.usual : "",kind});
        return list.back();
    };
    const auto angle = [&](Setting& setting) {
        setting.scale = degrees;
        setting.unit = "deg";
    };
    const auto& map = document().at("map");
    const auto& fidelity = now_.configuration.fidelity;
    if (panel == Panel::room) {
        add("Name","/scenarioId",scenario::document);
        add("Width","/map/columns",scenario::map,.5,Kind::columns);
        add("Depth","/map/rows",scenario::map,.5,Kind::rows);
        const auto& floor = add("Floor","/map/floorMaterial",scenario::map,0,Kind::floor);
        const auto look = value(floor);
        if (look == "floor" || look == "plain") add("Floor color","/materials/floor",scenario::materials,8);
        add("Wall color","/materials/wall",scenario::materials,8);
        add("Box color","/materials/obstacle",scenario::materials,8);
        // A light with a single source has a short form with other fields.
        const auto light = map.value("light",Json::object());
        const bool full = light.contains("ambient") || light.contains("directionals") || light.contains("points") ||
                          light.contains("contactStrength");
        if (full) {
            add("Ambient light","/map/light/ambient",scenario::light,.05,Kind::value,"0.4");
            if (light.contains("directionals")) {
                add("Main light","/map/light/directionals/0/intensity",scenario::directional,.05);
                add("Shadows","/map/light/directionals/0/shadowStrength",scenario::directional,.1);
            }
        } else add("Shadows","/map/light/shadowStrength",scenario::light,.1,Kind::value,"0.7272727272727273");
        add("Illuminance","/map/light/lux",scenario::light,50);
        add("Raised pad","/fidelity/raisedFloor",scenario::fidelity);
        add("Loose objects","/fidelity/objectMotion",scenario::fidelity);
        add("Texture seed","/materials/seed",scenario::materials,1);
        add("Grain","/materials/textureScale",scenario::materials,.25);
        add("Step rate","/fps",scenario::document,10);
    } else if (panel == Panel::object && object) {
        const auto& placed = now_.objects.at(*object);
        const bool box = std::string(placed.list) == "obstacles";
        const auto at = std::string("/map/")+placed.list+"/"+std::to_string(placed.index)+"/";
        const auto& group = box ? scenario::obstacle : scenario::instance;
        add("Name",at+"id",group);
        if (!box) add("Object",at+"asset",group,0,Kind::object);
        add("X (east)",at+"x",group,.05);
        add("Z (south)",at+"z",group,.05);
        angle(add("Turned left",at+"rotationRadians",group,15));
        if (box) {
            add("Width",at+"width",group,.05);
            add("Depth",at+"depth",group,.05);
            add("Height",at+"height",group,.05);
            add("Wall",at+"boundary",group);
        } else {
            add("Material",at+"material",group,0,Kind::material);
            add("Color",at+"color",group,8);
            add("Movable",at+"motion",group,0,Kind::movable);
            if (entry(*object).contains("motion")) {
                add("Mass",at+"motion/massKg",scenario::motion,.1);
                add("Friction",at+"motion/friction",scenario::motion,.05);
            }
        }
    } else if (panel == Panel::car) {
        add("X (east)","/spawn/x",scenario::spawn,.05);
        add("Z (south)","/spawn/z",scenario::spawn,.05);
        angle(add("Heading","/spawn/headingRadians",scenario::spawn,15));
        auto& length = add("Length","/vehicle/radius",scenario::vehicle,.02);
        length.scale = 2*body_half_length/body_radius;
        add("Wheelbase","/vehicle/wheelbase",scenario::vehicle,.02);
        angle(add("Steering lock","/vehicle/maxSteeringAngleRadians",scenario::vehicle,1));
        add("Drive","/fidelity/driveModel",scenario::fidelity);
        const bool rc = fidelity.drive_model == "rc";
        if (rc) add("Full speed","/fidelity/rc/fullSpeed",scenario::rc,.1);
        else {
            auto& speed = add("Full speed","/vehicle/speedUnitsPerFrame",scenario::vehicle,.1);
            speed.scale = now_.configuration.fps;
            speed.unit = "U/s";
        }
        add("Motor lag","/fidelity/startupLagMs",scenario::fidelity,50);
        if (rc) {
            add("Acceleration","/fidelity/rc/acceleration",scenario::rc,.5);
            add("Braking","/fidelity/rc/brakeDeceleration",scenario::rc,.5);
            add("Coasting","/fidelity/rc/coastDeceleration",scenario::rc,.05);
            add("Drag","/fidelity/rc/drag",scenario::rc,.1);
            add("Grip in turns","/fidelity/rc/lateralAcceleration",scenario::rc,.5);
            add("In reverse","/fidelity/rc/reverseRatio",scenario::rc,.05).unit = "of full";
            add("Reverse delay","/fidelity/rc/reverseDelaySeconds",scenario::rc,.02);
            add("Deadband","/fidelity/rc/deadband",scenario::rc,.01);
            add("Servo rate","/fidelity/rc/servoRate",scenario::rc,.5);
            add("Servo settling","/fidelity/rc/servoTimeSeconds",scenario::rc,.01);
        }
        if (document().contains("tour")) add("Tour start","/tour",scenario::document,0,Kind::tour);
    } else if (panel == Panel::camera) {
        add("Height","/camera/height",scenario::camera,.01);
        angle(add("Tilt down","/camera/pitchDownRadians",scenario::camera,1));
        add("Fisheye lens","/camera/fisheyeFovDegrees",scenario::camera,1);
        if (now_.configuration.projection.fisheye_fov_degrees == 0) {
            add("Field of view","/camera/verticalFovDegrees",scenario::camera,1);
            add("Distortion","/camera/barrelDistortion",scenario::camera,.02);
        }
        add("Dark corners","/camera/vignette",scenario::camera,.05);
        add("Sees from","/camera/near",scenario::camera,.01);
        add("Sees up to","/camera/far",scenario::camera,1);
    }
    return list;
}

// The stored value, or the one that the loader takes in its place.
Json SceneEdit::value(const Setting& setting) const {
    const auto& map = document().at("map");
    if (setting.kind == Kind::floor) {
        const auto& look = now_.configuration.fidelity.floor_texture;
        return look == "map" ? map.value("floorMaterial","floor") : look;
    }
    if (setting.kind == Kind::movable) return document().contains(setting.at);
    if (setting.kind == Kind::tour) return true;
    if (document().contains(setting.at)) return document().at(setting.at);
    return *setting.usual ? Json::parse(setting.usual) : Json();
}

std::string SceneEdit::text(const Setting& setting) const {
    const auto stored = value(setting);
    if (setting.kind == Kind::tour) return "its own";
    if (stored.is_null()) return as_made;
    if (stored.is_boolean()) return stored.get<bool>() ? "yes" : "no";
    if (stored.is_string()) return stored.get<std::string>();
    if (stored.is_array()) return exact(setting);
    if (setting.at.back() == "fisheyeFovDegrees" && stored == 0) return "none";
    return short_number(stored.get<double>()*setting.scale)+(*setting.unit ? " "+std::string(setting.unit) : "");
}

std::optional<std::array<int,3>> SceneEdit::color(const Setting& setting) const {
    if (setting.field->type != FieldType::color) return std::nullopt;
    const auto stored = value(setting);
    if (stored.is_null()) return std::nullopt;
    return stored.get<std::array<int,3>>();
}

std::string SceneEdit::exact(const Setting& setting) const {
    const auto stored = value(setting);
    if (stored.is_string()) return stored.get<std::string>();
    if (stored.is_array()) {
        std::string text;
        for (const auto& channel : stored) text += (text.empty() ? "" : ", ")+channel.dump();
        return text;
    }
    if (!stored.is_number()) return "";
    std::ostringstream text;
    text.precision(10);
    text << stored.get<double>()*setting.scale;
    return text.str();
}

std::string SceneEdit::limits(const Setting& setting) const {
    auto shown = *setting.field;
    if (shown.type != FieldType::number && shown.type != FieldType::whole) return "";
    shown.low *= setting.scale;
    shown.high *= setting.scale;
    shown.unit = setting.unit;
    return field_range(shown);
}

std::vector<std::string> SceneEdit::names(const Setting& setting) const {
    std::vector<std::string> list;
    if (setting.kind == Kind::object) for (const auto& object : assets_->objects) list.push_back(object.first);
    if (setting.kind == Kind::floor || setting.kind == Kind::material)
        for (const auto& material : assets_->materials) list.push_back(material.first);
    std::sort(list.begin(),list.end());
    if (setting.kind == Kind::floor) list.insert(list.begin(),std::begin(floor_looks),std::end(floor_looks));
    if (setting.kind == Kind::material) list.insert(list.begin(),as_made);
    return list;
}

void SceneEdit::put(const Setting& setting, Json value, bool gesture) {
    change([&](Json& document) {
        auto& map = document["map"];
        switch (setting.kind) {
        case Kind::columns: case Kind::rows:
            resize_room(map,setting.kind == Kind::columns,value.get<double>());
            break;
        case Kind::floor: {
            const bool look = std::find(std::begin(floor_looks),std::end(floor_looks),value) != std::end(floor_looks);
            if (look) document["fidelity"]["floorTexture"] = value;
            else {
                map["floorMaterial"] = value;
                if (document.value("fidelity",Json::object()).contains("floorTexture")) document["fidelity"]["floorTexture"] = "map";
            }
            break;
        }
        case Kind::movable:
            if (value == true) document[setting.at] = {{"massKg",1},{"friction",.5}};
            else document[setting.at.parent_pointer()].erase(setting.at.back());
            break;
        case Kind::tour: document.erase("tour"); break;
        default:
            if (value.is_null()) document[setting.at.parent_pointer()].erase(setting.at.back());
            else document[setting.at] = value;
        }
    },gesture);
}

void SceneEdit::enter(const Setting& setting, const std::string& text) {
    const auto refuse = [&](const std::string& expected) { throw std::invalid_argument(setting.label+" takes "+expected); };
    const auto& limits_of = *setting.field;
    const auto type = setting.kind == Kind::movable ? FieldType::flag : limits_of.type;
    switch (type) {
    case FieldType::number: case FieldType::whole: {
        const auto typed = number_from(text);
        if (!typed.is_number() || (type == FieldType::whole && !typed.is_number_unsigned()))
            refuse((type == FieldType::whole ? "a whole number " : "a number ")+limits(setting));
        if (setting.scale == 1) {
            const double number = typed.get<double>();
            if (!(number >= limits_of.low && number <= limits_of.high)) refuse("a number "+limits(setting));
            return put(setting,typed);
        }
        double stored = typed.get<double>()/setting.scale;
        // Converting a limit to its stored unit can overshoot by a rounding error.
        for (double limit : {limits_of.low,limits_of.high})
            if (std::abs(stored-limit) <= 1e-12*std::abs(limit)) stored = limit;
        if (!(stored >= limits_of.low && stored <= limits_of.high)) refuse("a number "+limits(setting));
        return put(setting,stored);
    }
    case FieldType::color: {
        if (text.empty() && !limits_of.required()) return put(setting,nullptr);
        auto plain = text;
        std::replace(plain.begin(),plain.end(),',',' ');
        Json color = Json::array();
        for (const auto& word : words(plain)) color.push_back(Json::parse(word,nullptr,false));
        if (!is_color(color)) refuse("red, green and blue from 0 to 255, such as 200, 190, 170");
        return put(setting,color);
    }
    case FieldType::flag:
        if (text != "yes" && text != "no") refuse("yes or no");
        return put(setting,text == "yes");
    case FieldType::choice: {
        const auto known = words(limits_of.choices);
        if (std::find(known.begin(),known.end(),text) == known.end()) refuse("one of "+std::string(limits_of.choices));
        return put(setting,text);
    }
    case FieldType::text: {
        const auto known = names(setting);
        if (!known.empty()) {
            if (std::find(known.begin(),known.end(),text) == known.end()) refuse("a name from its list");
            return put(setting,setting.kind == Kind::material && text == as_made ? Json() : Json(text));
        }
        if (text.empty()) refuse("a name");
        if (setting.at.back() == "id")
            for (const auto& placed : now_.objects)
                if (placed.object->id == text && text != value(setting)) throw std::invalid_argument("Another object is called "+text);
        return put(setting,text);
    }
    default: break;
    }
}

bool SceneEdit::step(const Setting& setting, int direction, bool gesture) {
    const auto stored = value(setting);
    const auto& limits_of = *setting.field;
    const auto cycle = [&](const std::vector<std::string>& known, const std::string& current) {
        const auto at = std::find(known.begin(),known.end(),current)-known.begin();
        const auto count = std::ptrdiff_t(known.size());
        enter(setting,known[std::size_t((at+direction+count)%count)]);
        return true;
    };
    if (setting.kind == Kind::tour) { put(setting,nullptr); return true; }
    if (stored.is_boolean()) { put(setting,!stored.get<bool>()); return true; }
    if (limits_of.type == FieldType::choice) return cycle(words(limits_of.choices),stored.get<std::string>());
    if (const auto known = names(setting); !known.empty()) return cycle(known,text(setting));
    if (limits_of.type == FieldType::color) {
        // Lighter or darker, in even steps until one channel is at its end.
        const Json base = stored.is_null() ? Json{200,200,200} : stored;
        const int low = std::min({base[0].get<int>(),base[1].get<int>(),base[2].get<int>()});
        const int high = std::max({base[0].get<int>(),base[1].get<int>(),base[2].get<int>()});
        const int by = direction > 0 ? std::min(int(setting.step),255-high) : -std::min(int(setting.step),low);
        if (!by && !stored.is_null()) return false;
        put(setting,Json{base[0].get<int>()+by,base[1].get<int>()+by,base[2].get<int>()+by},gesture);
        return true;
    }
    if (!stored.is_number()) return false;
    // Go to the next multiple of the step, and stop exactly at a limit.
    const double shown = stored.get<double>()*setting.scale, place = shown/setting.step;
    double next = (direction > 0 ? std::floor(place+1e-6)+1 : std::ceil(place-1e-6)-1)*setting.step;
    const double low = limits_of.low*setting.scale, high = limits_of.high*setting.scale;
    if (setting.at.back() == "fisheyeFovDegrees") {
        if (next > 0 && next < 40) next = direction > 0 ? 40 : 0; // no lens in between
    } else if (setting.at.back() == "rotationRadians" || setting.at.back() == "headingRadians") next = wrapped(next/degrees)*degrees;
    next = std::clamp(next,low,high);
    if (std::abs(next-shown) < 1e-9) return false;
    if (limits_of.type == FieldType::whole) put(setting,static_cast<std::uint64_t>(std::llround(next)),gesture);
    else put(setting,std::clamp(setting.scale == 1 ? tidy(next) : next/setting.scale,limits_of.low,limits_of.high),gesture);
    return true;
}

std::vector<std::string> SceneEdit::facts(Panel panel, std::optional<std::size_t> object) const {
    const auto& c = now_.configuration;
    const auto length = [](double value) { return short_number(std::round(value*100)/100); };
    if (panel == Panel::object && object) {
        const auto& box = now_.objects.at(*object).box;
        std::size_t solids = 0;
        const auto& own = *now_.objects[*object].object;
        for_each_solid(own,[&](const ObjectInstance&, const Solid&) { ++solids; });
        std::vector<std::string> list{length(box.high.x-box.low.x)+" x "+length(box.high.z-box.low.z)+" x "+length(box.high.y)+" U, "+
                                      (solids ? "solid" : "the car passes through")};
        // Walls meet in the corners of a room. Anything else probably should not.
        const auto wall = [&](std::size_t i) { return entry(i).value("boundary",false); };
        std::string inside;
        for (std::size_t i=0;i<now_.objects.size();++i)
            if (i != *object && !(wall(i) && wall(*object)) && overlap(own,*now_.objects[i].object))
                inside += (inside.empty() ? "Stands in " : ", ")+now_.objects[i].object->id;
        if (!inside.empty()) list.push_back(inside);
        return list;
    }
    if (panel == Panel::car) {
        const contact::Chassis chassis(c.vehicle);
        const double scale = c.vehicle.radius/body_radius, lock = std::tan(c.vehicle.max_steering_angle);
        return {length(2*body_half_length*scale)+" x "+length(2*body_half_width*scale)+" x "+length(chassis.height)+" U, faces "+
                    compass(spawn().direction),
                lock > 0 ? "Turning radius "+length(c.vehicle.wheelbase/lock)+" U" : "Drives only straight"};
    }
    if (panel == Panel::camera) {
        return {"Sees "+std::to_string(std::lround(view_across()))+" deg across at 4:3"};
    }
    return {};
}

double SceneEdit::view_across() const {
    const auto& lens = now_.configuration.projection;
    const auto edge = LensRays({320,240},lens.vertical_fov_degrees,lens.barrel_distortion,lens.fisheye_fov_degrees).at(0,120);
    return 2*std::atan2(-edge.x,edge.z)*degrees;
}

std::optional<std::size_t> SceneEdit::object_at(Vec p, double reach) const {
    std::optional<std::size_t> best;
    std::pair<bool,double> least;
    for (std::size_t i=0;i<now_.objects.size();++i) {
        const auto& [object,list,index,box] = now_.objects[i];
        const auto& pose = object->pose;
        const Vec q = rotate({p.x-pose.position.x,p.z-pose.position.z},std::cos(pose.rotation),-std::sin(pose.rotation));
        if (q.x < box.low.x-reach || q.x > box.high.x+reach || q.z < box.low.z-reach || q.z > box.high.z+reach) continue;
        const std::pair<bool,double> rank{hangs(box),(box.high.x-box.low.x)*(box.high.z-box.low.z)};
        if (best && !(rank < least)) continue;
        best = i;
        least = rank;
    }
    return best;
}

std::string SceneEdit::unused_name(std::string base) const {
    std::set<std::string> taken;
    for (const auto& placed : now_.objects) taken.insert(placed.object->id);
    if (!taken.count(base)) return base;
    // "crate-2" goes on with "crate-3".
    const auto dash = base.find_last_not_of("0123456789");
    if (dash != base.npos && dash > 0 && dash+1 < base.size() && base[dash] == '-') base.resize(dash);
    int number = 2;
    while (taken.count(base+"-"+std::to_string(number))) ++number;
    return base+"-"+std::to_string(number);
}

// Look for a free place from the middle outwards, clear of everything solid
// and of the car. Without one the object goes where it was wanted.
std::size_t SceneEdit::add(Json added, const char* list, Vec near) {
    const auto room = now_.configuration.map;
    const auto car = spawn();
    const double scale = now_.configuration.vehicle.radius/body_radius;
    auto body = std::make_shared<Asset>();
    body->collision = CollisionBox{2.4*body_half_length*scale,2.4*body_half_width*scale};
    const ObjectInstance chassis{{},{car.position,-std::atan2(car.direction.z,car.direction.x)},body,{},{}};

    // Load it once to get its shape, then only move that around.
    auto trial = document();
    added["x"] = added["z"] = 0;
    auto& entries = trial["map"][list];
    if (entries.is_null()) entries = Json::array();
    entries.push_back(added);
    const auto scene = load(trial);
    const auto shape = std::find_if(scene.objects.begin(),scene.objects.end(),[&](const Placed& placed) {
        return std::string(placed.list) == list && placed.index+1 == entries.size();
    });
    auto candidate = *shape->object;
    Placed placed{&candidate,shape->list,shape->index,shape->box};
    const auto free = [&](Vec at) {
        candidate.pose.position = at;
        for (const Vec p : placed.corners())
            if (std::abs(p.x) > room->columns/2 || std::abs(p.z) > room->rows/2) return false;
        if (overlap(candidate,chassis)) return false;
        return std::none_of(room->objects.begin(),room->objects.end(),[&](const auto& other) { return overlap(candidate,other); });
    };
    constexpr double spacing = .25;
    const auto snapped = [&](double v) { return std::round(v/.05)*.05; };
    Vec place{tidy(snapped(near.x)),tidy(snapped(near.z))};
    const int rings = std::min(40,int(std::ceil(std::max(room->columns,room->rows)/spacing)));
    const auto search = [&] {
        for (int ring=0;ring<=rings;++ring)
            for (int i=-ring;i<=ring;++i)
                for (int j=-ring;j<=ring;++j) {
                    if (std::max(std::abs(i),std::abs(j)) != ring) continue;
                    const Vec at{tidy(place.x+i*spacing),tidy(place.z+j*spacing)};
                    if (free(at)) return at;
                }
        // Not exactly on top of the object that it copies.
        return Vec{tidy(place.x+(place.x > 0 ? -spacing : spacing)),tidy(place.z+(place.z > 0 ? -spacing : spacing))};
    };
    place = search();
    added["x"] = place.x;
    added["z"] = place.z;
    change([&](Json& document) {
        auto& target = document["map"][list];
        if (target.is_null()) target = Json::array();
        target.push_back(added);
    });
    for (std::size_t i=0;i<now_.objects.size();++i)
        if (std::string(now_.objects[i].list) == list && now_.objects[i].index+1 == document().at("map").at(list).size()) return i;
    throw std::logic_error("The added object is missing");
}

std::size_t SceneEdit::add_box(Vec near) {
    return add({{"id",unused_name("box")},{"width",.6},{"depth",.4},{"height",.4},{"rotationRadians",0},{"boundary",false}},
               "obstacles",near);
}

std::size_t SceneEdit::add_object(const std::string& asset, Vec near) {
    return add({{"id",unused_name(asset)},{"asset",asset},{"rotationRadians",0}},"instances",near);
}

std::size_t SceneEdit::duplicate(std::size_t object) {
    auto copy = entry(object);
    const auto& placed = now_.objects[object];
    copy["id"] = unused_name(placed.object->id.empty() ? "object" : placed.object->id);
    return add(std::move(copy),placed.list,placed.object->pose.position);
}

void SceneEdit::remove(std::size_t object) {
    const auto placed = now_.objects.at(object);
    change([&](Json& document) { document["map"][placed.list].erase(placed.index); });
}

void SceneEdit::move(std::size_t object, Vec to, bool gesture) {
    change([&](Json& document) {
        auto& target = entry(document,now_.objects.at(object));
        target["x"] = tidy(to.x);
        target["z"] = tidy(to.z);
    },gesture);
}

void SceneEdit::turn(std::size_t object, double radians, bool gesture) {
    change([&](Json& document) { entry(document,now_.objects.at(object))["rotationRadians"] = wrapped(radians); },gesture);
}

void SceneEdit::resize(std::size_t object, Vec center, double width, double depth, bool gesture) {
    change([&](Json& document) {
        auto& target = entry(document,now_.objects.at(object));
        target["x"] = tidy(center.x);
        target["z"] = tidy(center.z);
        target["width"] = tidy(width);
        target["depth"] = tidy(depth);
    },gesture);
}

void SceneEdit::move_car(Vec to, bool gesture) {
    change([&](Json& document) {
        document["spawn"]["x"] = tidy(to.x);
        document["spawn"]["z"] = tidy(to.z);
    },gesture);
}

void SceneEdit::turn_car(double radians, bool gesture) {
    change([&](Json& document) { document["spawn"]["headingRadians"] = wrapped(radians); },gesture);
}
}
