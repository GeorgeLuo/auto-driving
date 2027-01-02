#include "lab/clearance.hpp"
#include "lab/commands.hpp"
#include "lab/files.hpp"
#include "lab/lockstep.hpp"
#include "lab/overview.hpp"
#include "lab/pictures.hpp"
#include "lab/scene.hpp"
#include "physics/contact.hpp"
#include "scene/asset_loader.hpp"
#include "sensor/jpeg.hpp"
#include "server/arguments.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;

constexpr auto map_usage =
    "usage: native-sim-map new NAME [--columns C] [--rows R] [--patch JSON]...\n"
    "       native-sim-map show MAP [--patch JSON]... [--picture FILE.jpg]\n"
    "       native-sim-map car MAP\n"
    "       native-sim-map fields\n"
    "       native-sim-map objects [--picture FILE.jpg]\n"
    "Write a map of your own and look at it without the desktop.\n"
    "  new      print a complete scenario: an empty room with four walls and a car\n"
    "  show     print the sizes of the car and of every object, and the space at the start.\n"
    "           This is for the evaluator. Keep it away from a policy\n"
    "  car      print the car and camera of a map as a patch for any other map\n"
    "  fields   print every field of a scenario with its limits, unit and default\n"
    "  objects  print the objects that a map can place, and the names of the materials\n"
    "A picture must be a new file. Use native-sim-check to test whether a map works.\n"
    "Exit status: 0 on success, 1 if the map has mistakes, 2 if the command did not run.\n";

struct Arguments {
    std::string command, name;
    Json patch = Json::object();
    fs::path picture;
    double columns = 6, rows = 6;
};

double size_argument(const std::string& text) {
    const auto value = Json::parse(text,nullptr,false);
    if (!value.is_number()) throw std::invalid_argument("Expected a size in map units, not "+text);
    return value.get<double>();
}

Arguments parse(int argc, char** argv) {
    Arguments args{argv[1],{},Json::object(),{}};
    const auto& command = args.command;
    const bool named = command == "new" || command == "show" || command == "car";
    if (!named && command != "fields" && command != "objects") throw std::invalid_argument("Unknown command: "+command);
    int i = 2;
    if (named) {
        if (i == argc || !output_argument(argv[i]))
            throw std::invalid_argument(command == "new" ? "Give the map a name" : "Name a map file");
        args.name = argv[i++];
    }
    std::set<std::string> seen;
    for (;i<argc;i+=2) {
        const std::string flag = argv[i];
        const bool known = ((flag == "--columns" || flag == "--rows") && command == "new") ||
                           (flag == "--patch" && (command == "new" || command == "show")) ||
                           (flag == "--picture" && (command == "show" || command == "objects"));
        if (!known) throw std::invalid_argument("Unknown option for "+command+": "+flag);
        if (i+1 == argc || (!seen.insert(flag).second && flag != "--patch"))
            throw std::invalid_argument("Duplicate option or missing value for "+flag);
        const std::string value = argv[i+1];
        if (flag == "--columns") args.columns = size_argument(value);
        else if (flag == "--rows") args.rows = size_argument(value);
        else if (flag == "--patch") args.patch = varied_scene(std::move(args.patch),recording_json(value,32,100000));
        else {
            if (!output_argument(value)) throw std::invalid_argument("Expected a file after --picture");
            args.picture = value;
            if (fs::exists(fs::symlink_status(args.picture))) throw std::invalid_argument(value+" already exists. Name a new picture");
        }
    }
    return args;
}

double rounded(double value) { return std::round(value*1e4)/1e4; }
std::string json_text(const Json& value) { return value.dump(1,' ',false,Json::error_handler_t::replace)+"\n"; }
void save_picture(const fs::path& path, const DecodedImage& image) {
    const auto bytes = encode_jpeg(image.rgb,image.size,.92);
    write_complete_file(path,{reinterpret_cast<const char*>(bytes.data()),bytes.size()},false);
}

Json describe_car(const Configuration& configuration) {
    const auto& vehicle = configuration.vehicle;
    const auto& fidelity = configuration.fidelity;
    const double scale = vehicle.radius/body_radius, lock = std::tan(vehicle.max_steering_angle);
    const bool rc = fidelity.drive_model == "rc";
    return {{"length",rounded(2*body_half_length*scale)},{"width",rounded(2*body_half_width*scale)},
            {"height",rounded(contact::Chassis(vehicle).height)},
            {"turningRadius",lock > 0 ? Json(rounded(vehicle.wheelbase/lock)) : Json()},
            {"driveModel",fidelity.drive_model},
            {"fullSpeedUnitsPerSecond",rounded(rc ? fidelity.rc.full_speed : vehicle.speed*configuration.fps)}};
}

Json describe_start(const Json& scene, const std::shared_ptr<const AssetCatalog>& assets) {
    try {
        const auto start = spawned(scene,assets);
        const auto close = nearest(start);
        return {{"fits",true},{"clearance",rounded(close.gap)},
                {"nearest",close.object ? Json(close.object->id) : Json("the edge of the map")}};
    } catch (const PoseConflict& conflict) {
        return {{"fits",false},{"inTheWay",conflict.obstacle ? *conflict.obstacle : "the edge of the map"}};
    }
}

Json describe_objects(const Configuration& configuration, Json& overlaps) {
    const auto& map = *configuration.map;
    const auto placed = placed_objects(configuration.document,map);
    const VerticalBand band{0,contact::Chassis(configuration.vehicle).height};
    Json objects = Json::array();
    for (const auto& entry : placed) {
        const auto& object = *entry.object;
        const auto corners = entry.corners();
        Vec low = corners[0], high = low;
        for (const Vec p : corners) {
            low = {std::min(low.x,p.x),std::min(low.z,p.z)};
            high = {std::max(high.x,p.x),std::max(high.z,p.z)};
        }
        bool blocks = false;
        for_each_solid(object,[&](const ObjectInstance&, const Solid& solid) { blocks |= intersects(solid,band); });
        const auto& source = configuration.document.at("map").at(entry.list).at(entry.index);
        Json description = {{"id",object.id},{"list",entry.list},{"center",{rounded(object.pose.position.x),rounded(object.pose.position.z)}},
            {"x",{rounded(low.x),rounded(high.x)}},{"z",{rounded(low.z),rounded(high.z)}},
            {"y",{rounded(entry.box.low.y),rounded(entry.box.high.y)}},{"blocksCar",blocks},
            {"movable",object.motion && configuration.fidelity.object_motion}};
        if (source.contains("asset")) description["asset"] = source.at("asset");
        objects.push_back(std::move(description));
    }
    // Walls meet at every corner of a room. Anything else probably should not.
    auto wall = [&](const Placed& entry) {
        return configuration.document.at("map").at(entry.list).at(entry.index).value("boundary",false);
    };
    for (std::size_t i=0;i<placed.size();++i)
        for (std::size_t j=i+1;j<placed.size();++j)
            if (!(wall(placed[i]) && wall(placed[j])) && overlap(*placed[i].object,*placed[j].object))
                overlaps.push_back({placed[i].object->id,placed[j].object->id});
    return objects;
}

Json describe(const Json& scene, const Configuration& configuration, const std::shared_ptr<const AssetCatalog>& assets) {
    Json overlaps = Json::array(), notes = Json::array();
    auto objects = describe_objects(configuration,overlaps);
    for (const auto& note : map_notes(scene,*configuration.map)) notes.push_back({{"code",note.code},{"message",note.message}});
    return {{"classification","non-sensor"},{"scenarioId",scene.at("scenarioId")},
            {"room",{{"x",{-configuration.map->columns/2,configuration.map->columns/2}},
                     {"z",{-configuration.map->rows/2,configuration.map->rows/2}}}},
            {"car",describe_car(configuration)},{"start",describe_start(scene,assets)},
            {"objects",std::move(objects)},{"overlaps",std::move(overlaps)},{"notes",std::move(notes)}};
}

void list_objects(const AssetCatalog& assets) {
    std::cout << "Objects for map.instances, with width x depth x height in map units:\n";
    for (const auto& object : catalog_objects(assets)) {
        std::ostringstream size;
        const auto& box = object.box;
        size << std::fixed << std::setprecision(2) << box.high.x-box.low.x << " x " << box.high.z-box.low.z << " x " << box.high.y;
        std::cout << "  " << std::left << std::setw(24) << object.name << std::setw(22) << size.str();
        if (!object.solids) std::cout << "the car passes through";
        else if (object.low > 0) std::cout << "solid from " << field_number(rounded(object.low)) << " up";
        else std::cout << "solid";
        std::cout << (object.solids > 32 ? ", cannot move\n" : "\n");
    }
    std::vector<std::string> names;
    for (const auto& material : assets.materials) names.push_back(material.first);
    std::sort(names.begin(),names.end());
    std::cout << "\nMaterials for map.floorMaterial and for material of an instance:\n ";
    std::size_t column = 1;
    for (const auto& name : names) {
        if (column+1+name.size() > 78) { std::cout << "\n "; column = 1; }
        std::cout << ' ' << name;
        column += 1+name.size();
    }
    std::cout << '\n';
}

DecodedImage picture_objects(const AssetCatalog& assets) {
    const auto renderer = make_renderer("software");
    static const std::atomic_bool keep{false};
    OverviewSection section;
    for (const auto& object : catalog_objects(assets)) {
        const auto& box = object.box;
        auto size = [&](double low, double high) { return field_number(std::round((high-low)*100)/100); };
        OverviewTile tile{object.name,size(box.low.x,box.high.x)+" x "+size(box.low.z,box.high.z)+" x "+size(0,box.high.y)+" U"};
        tile.picture = [&,name=object.name] { return *object_picture(*renderer,assets,name,overview_picture,keep); };
        if (!object.solids) tile.mark = "not solid";
        section.tiles.push_back(std::move(tile));
    }
    Overview sheet{"Objects for map.instances","Width x depth x height in map units, seen from the south east"};
    sheet.sections.push_back(std::move(section));
    // One file is easier to look at than several pages.
    DecodedImage whole{};
    draw_overview(sheet,[&](const DecodedImage& page) {
        const auto end = whole.rgb.size();
        whole.size = {page.size.width,whole.size.height+page.size.height};
        whole.rgb.resize(end+page.rgb.size());
        std::copy(page.rgb.begin(),page.rgb.end(),whole.rgb.data()+end);
    });
    return whole;
}

void run(const Arguments& args, const fs::path& asset_dir) {
    if (args.command == "fields") {
        std::cout << field_reference();
        return;
    }
    const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(asset_dir));
    if (args.command == "objects") {
        if (!args.picture.empty()) save_picture(args.picture,picture_objects(*assets));
        list_objects(*assets);
        return;
    }
    const auto scene = varied_scene(args.command == "new" ? empty_room(args.name,args.columns,args.rows) : read_scene(args.name),args.patch);
    const auto configuration = load_configuration(scene,*assets);
    if (args.command == "new") {
        spawned(scene,assets);
        std::cout << scene_text(scene);
    } else if (args.command == "car") {
        std::cout << car_patch(scene).dump() << '\n';
    } else {
        if (!args.picture.empty()) save_picture(args.picture,labelled_plan(*make_renderer("software"),configuration,900));
        std::cout << json_text(describe(scene,configuration,assets));
    }
}
}

int sim::lab::map_command(int argc, char** argv, const fs::path& asset_dir) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << map_usage;
        return 0;
    }
    if (argc < 2) {
        std::cerr << map_usage;
        return 2;
    }
    try {
        run(parse(argc,argv),asset_dir);
        if (!std::cout.flush()) throw std::runtime_error("The output was closed");
        return 0;
    } catch (const DocumentError& error) {
        for (const auto& problem : error.problems) std::cerr << "Native simulator map: " << problem.message << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "Native simulator map: " << error.what() << '\n';
        return 2;
    }
}
