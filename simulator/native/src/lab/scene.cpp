#include "lab/scene.hpp"
#include "scene/scenario.hpp"
#include <algorithm>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>

namespace sim::lab {
namespace {
constexpr std::size_t most_bytes = 1024*1024;

// Make every optional field explicit that has a fixed default.
void fill_in(Json& object, const FieldGroup& group) {
    for (const auto& field : group)
        if (!field.required() && *field.usual && !object.contains(field.name)) object[field.name] = Json::parse(field.usual);
}

std::string cell(const Field& field) {
    switch (field.type) {
    case FieldType::number: case FieldType::whole: {
        auto text = field_range(field).substr(5); // without "from"
        return field.type == FieldType::whole ? "whole number, "+text : text;
    }
    case FieldType::text: return field.low ? "text, not empty" : "text";
    case FieldType::flag: return "true or false";
    case FieldType::color: return "[R, G, B], 0 to 255";
    case FieldType::choice: {
        std::string text = "`"+std::string(field.choices)+"`";
        for (std::size_t at=0;(at = text.find(' ',at)) != text.npos;at+=4) text.replace(at,1,"`, `");
        return text;
    }
    case FieldType::object: return "object";
    case FieldType::list: return "list, "+field_number(field.low)+" to "+field_number(field.high)+" entries";
    }
    return "";
}

void describe(const FieldGroup& group, const std::string& path, std::string& text) {
    for (const auto& field : group) {
        const auto name = field_path(path,field.name)+(field.type == FieldType::list ? "[]" : "");
        const std::string usual = field.required() ? "required" : *field.usual ? "`"+std::string(field.usual)+"`" : "optional";
        text += "| `"+name+"` | "+cell(field)+" | "+usual+" | "+field.about+" |\n";
        if (field.inner) describe(*field.inner,name,text);
    }
}
}

Json empty_room(const std::string& name, double columns, double rows) {
    // Walls straddle the edge, which is solid as well.
    constexpr double thick = .18, height = 2.4;
    Json walls = Json::array();
    auto wall = [&](const char* id, double x, double z, double width, double depth) {
        walls.push_back({{"id",id},{"x",x},{"z",z},{"width",width},{"depth",depth},{"height",height},
                         {"rotationRadians",0},{"boundary",true}});
    };
    wall("wall-north",0,-rows/2,columns+thick,thick);
    wall("wall-south",0,rows/2,columns+thick,thick);
    wall("wall-west",-columns/2,0,thick,rows+thick);
    wall("wall-east",columns/2,0,thick,rows+thick);
    const Json sun = {{"direction",{{"x",-.6},{"y",1.2},{"z",.7}}},{"intensity",.45},{"shadowStrength",.9},{"shadowSoftness",.02}};
    return {{"scenarioId",name},{"fps",60},
            {"map",{{"columns",columns},{"rows",rows},{"obstacles",std::move(walls)},{"instances",Json::array()},
                    {"floorMaterial","floor"},
                    {"light",{{"ambient",.62},{"directionals",Json::array({sun})},{"contactStrength",.5},{"lux",300}}}}},
            {"spawn",{{"x",0},{"z",std::max(0.,rows/2-.9)},{"headingRadians",-pi/2}}},
            {"vehicle",{{"radius",.26},{"wheelbase",.46},{"maxSteeringAngleRadians",.65},{"speedUnitsPerFrame",.037}}},
            {"camera",{{"height",.16},{"pitchDownRadians",.05},{"verticalFovDegrees",70},{"near",.04},{"far",30},
                       {"barrelDistortion",.12},{"vignette",.1}}},
            {"materials",{{"floor",{186,158,124}},{"obstacle",{184,135,82}},{"wall",{238,235,227}},
                          {"seed",1u},{"textureScale",1}}},
            {"fidelity",{{"floorTexture","wood"},{"objectMotion",true}}}};
}

Json car_patch(const Json& document) {
    Json car = {{"fps",document.at("fps")},{"vehicle",document.at("vehicle")},{"camera",document.at("camera")}};
    fill_in(car["camera"],scenario::camera);
    Json fidelity = document.value("fidelity",Json::object());
    for (const char* room : {"floorTexture","raisedFloor","objectMotion"}) fidelity.erase(room);
    Json drive = {{"driveModel",fidelity.value("driveModel","ideal")},{"startupLagMs",fidelity.value("startupLagMs",Json(0))}};
    if (drive.at("driveModel") == "rc") {
        drive["rc"] = fidelity.value("rc",Json::object());
        fill_in(drive["rc"],scenario::rc);
    }
    car["fidelity"] = std::move(drive);
    return car;
}

std::string field_reference() {
    std::string text = "| Field | Value | Default | Meaning |\n| --- | --- | --- | --- |\n";
    describe(scenario::document,"",text);
    return text;
}

std::vector<CatalogObject> catalog_objects(const AssetCatalog& assets) {
    std::vector<CatalogObject> objects;
    for (const auto& [name,asset] : assets.objects) {
        double low = std::numeric_limits<double>::infinity();
        if (asset->collision) low = asset->collision_band.bottom;
        for (const auto& solid : asset->solids) low = std::min(low,solid.bottom);
        objects.push_back({name,object_box(*asset),asset->solids.size()+asset->collision.has_value(),low});
    }
    std::sort(objects.begin(),objects.end(),[](const auto& a, const auto& b) { return a.name < b.name; });
    return objects;
}

Json read_scene(const std::filesystem::path& path, std::string* source) {
    std::ifstream file(path,std::ios::binary);
    // Messages can end up in a report, so they keep only the name of the file.
    const auto name = path.filename().string();
    if (!file) throw std::invalid_argument("Cannot open JSON file: "+name);
    std::string text(most_bytes+1,'\0');
    file.read(text.data(),static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(file.gcount()));
    if (file.bad() || text.empty()) throw std::invalid_argument("Cannot read "+name);
    if (text.size() > most_bytes) throw std::invalid_argument(name+" is larger than 1 MiB");
    if (text.find('\0') != text.npos) throw std::invalid_argument("NUL in "+name);
    std::vector<std::set<std::string>> open;
    auto inspect = [&](int depth, Json::parse_event_t event, Json& value) {
        using Event = Json::parse_event_t;
        if (depth > 32) throw std::invalid_argument(name+" is nested too deeply for a scenario");
        if (event == Event::object_start) open.emplace_back();
        if (event == Event::object_end) open.pop_back();
        // The parser would silently keep one of the two.
        if (event == Event::key && !open.back().insert(value.get<std::string>()).second)
            throw std::invalid_argument(name+" sets the field "+value.get<std::string>()+" twice in one object");
        return true;
    };
    try {
        auto document = Json::parse(text,inspect);
        if (source) *source = std::move(text);
        return document;
    }
    catch (const Json::parse_error& error) { throw std::invalid_argument(name+": "+error.what()); }
}

std::string scene_text(const Json& document) { return document.dump(2,' ',false,Json::error_handler_t::replace)+"\n"; }
}
