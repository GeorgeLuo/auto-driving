// What a scenario document may hold, how a patch changes one object, and
// whether pictures, sizes and notes agree with what the car runs into.
#include "lab/check.hpp"
#include "lab/images.hpp"
#include "lab/lockstep.hpp"
#include "lab/pictures.hpp"
#include "lab/plan.hpp"
#include "lab/scene.hpp"
#include "physics/contact.hpp"
#include "scene/asset_loader.hpp"
#include "scene/scenario.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
using Assets = std::shared_ptr<const AssetCatalog>;
using Camera = std::shared_ptr<const Renderer>;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

template<class F>
void rejects(const std::string& reason, F&& work) {
    try { work(); }
    catch (const std::exception& error) {
        check(std::string(error.what()).find(reason) != std::string::npos,"Expected \""+reason+"\" in: "+error.what());
        return;
    }
    throw std::runtime_error("Accepted something with this problem: "+reason);
}

Json box(const std::string& id, double x, double z, double width, double depth, double height, double turned) {
    return {{"id",id},{"x",x},{"z",z},{"width",width},{"depth",depth},{"height",height},{"rotationRadians",turned},{"boundary",false}};
}

Json furnished() {
    auto scene = empty_room("map-test",5,4);
    scene["map"]["obstacles"].push_back(box("crate",1.2,-.4,.7,.4,.5,.5));
    scene["map"]["instances"] = {{{"id","cone"},{"asset","slalom"},{"x",-1.1},{"z",.3},{"rotationRadians",.2},
                                  {"motion",{{"massKg",2.8},{"friction",.6}}}},
                                 {{"id","chair"},{"asset","office-chair"},{"x",-.4},{"z",-1.2},{"rotationRadians",2}}};
    return scene;
}

// Every number that the reference gives as a limit must itself be accepted,
// and the text of a default must be a valid value of its field.
void limits(const FieldGroup& group, std::size_t& numbers) {
    for (const auto& field : group) {
        if (field.type == FieldType::number || field.type == FieldType::whole) {
            auto text = field_range(field).substr(5);
            char* rest = nullptr;
            const double low = std::strtod(text.c_str(),&rest), high = std::strtod(rest+4,nullptr);
            check(low >= field.low && high <= field.high && low <= field.low+1e-5*std::abs(field.low) &&
                  high >= field.high-1e-5*std::abs(field.high),std::string("Limits of ")+field.name+": "+text);
            ++numbers;
        }
        if (!field.required() && *field.usual) {
            FieldProblems problems;
            check_fields({{field.name,Json::parse(field.usual)}},{&field,1},"",problems);
            check(problems.empty(),std::string("The default of ")+field.name+" is not valid");
        }
        if (field.inner) limits(*field.inner,numbers);
    }
}

// Remove each required field of a complete document in turn.
void missing(const Json& scene, const Json& object, const FieldGroup& group, const std::string& path, const Assets& assets, int& count) {
    for (const auto& field : group) {
        if (!object.contains(field.name)) continue;
        const auto at = path+"/"+field.name;
        if (field.required()) {
            auto broken = scene;
            broken[Json::json_pointer(path)].erase(field.name);
            const auto problems = document_problems(broken,*assets);
            check(problems.size() == 1 && problems[0].message.rfind("Missing field: ",0) == 0 &&
                  problems[0].path.size() >= std::string(field.name).size(),"Without "+at+": "+std::to_string(problems.size())+" problems");
            ++count;
        }
        auto wrong = scene;
        wrong[Json::json_pointer(at)] = Json::array({Json::array()});
        const auto problems = document_problems(wrong,*assets);
        check(problems.size() == 1 && problems[0].message.find(field.name) != std::string::npos,"A wrong type at "+at);
        if (field.type == FieldType::object && field.inner) missing(scene,object.at(field.name),*field.inner,at,assets,count);
        if (field.type == FieldType::list && field.inner && !object.at(field.name).empty())
            missing(scene,object.at(field.name)[0],*field.inner,at+"/0",assets,count);
    }
}

void fields(const Assets& assets) {
    std::size_t numbers = 0;
    limits(scenario::document,numbers);
    check(numbers > 60,"Too few numbers in the reference");
    const auto reference = field_reference();
    check(reference.find("| `map.light.points[].range` | 0.01 to 100 U | `4` |") != std::string::npos &&
          reference.find("| `materials.seed` | whole number, 0 to 4294967295 | required |") != std::string::npos,"Reference: "+reference);

    const auto scene = furnished();
    check(document_problems(scene,*assets).empty(),"The furnished room does not load");
    int count = 0;
    missing(scene,scene,scenario::document,"",assets,count);
    check(count >= 40,"Too few required fields");

    // All mistakes at once, each with its place, name, limits and value.
    auto broken = scene;
    broken["vehicle"]["wheelBase"] = .4;
    broken["vehicle"].erase("wheelbase");
    broken["map"]["obstacles"][4]["width"] = 0;
    broken["map"]["instances"][0]["asset"] = "chair";
    broken["map"]["instances"][1]["x"] = "1";
    broken["camera"]["far"] = .02;
    broken["camera"]["fisheyeFovDegrees"] = 20;
    broken["fidelity"]["rc"] = {{"fullSpeed",.001}};
    broken["map"]["light"]["direction"] = {{"x",0},{"y",1},{"z",0}};
    std::string text;
    for (const auto& problem : document_problems(broken,*assets)) text += problem.path+": "+problem.message+"\n";
    const auto expected =
        "map.obstacles[4].width: map.obstacles[4].width (crate) must be a number from 0.001 to 2000 U, not 0\n"
        "map.instances[1].x: map.instances[1].x (chair) must be a number from -1000 to 1000 U, not \"1\"\n"
        "vehicle.wheelBase: Unknown field: vehicle.wheelBase. Expected speedUnitsPerFrame, wheelbase, radius or maxSteeringAngleRadians\n"
        "vehicle.wheelbase: Missing field: vehicle.wheelbase\n"
        "map.instances[0].asset: Unknown asset: chair in map.instances[0]. Similar: dining-chair, office-chair\n"
        "map.light.direction: map.light.direction describes a single light. Beside ambient, directionals, points or contactStrength it belongs into an entry of map.light.directionals\n"
        "fidelity.rc.fullSpeed: fidelity.rc.fullSpeed must be zero or at least 0.01 U/s, not 0.001\n"
        "camera.far: camera.far must lie at least 0.001 U beyond camera.near, which is 0.04\n"
        "camera.fisheyeFovDegrees: camera.fisheyeFovDegrees must be 0 or from 40 to 170 deg, not 20\n";
    check(text == expected,"Problems:\n"+text);
    rejects("(and 8 more problems)",[&] { World(broken,assets); });

    auto many = scene;
    for (int i=0;i<300;++i) many["map"]["obstacles"].push_back(box("b"+std::to_string(i),0,0,0,0,0,0));
    check(document_problems(many,*assets).size() == 100,"A broken generator makes an endless list");
    auto crowded = scene;
    for (int i=0;i<994;++i) crowded["map"]["obstacles"].push_back(box("b"+std::to_string(i),0,0,1,1,1,0));
    const auto crowd = document_problems(crowded,*assets);
    check(crowd.size() == 1 && crowd[0].message.find("not 1001") != std::string::npos,"Limit for both lists together");
    for (const Json& other : {Json(),Json::array(),Json("room"),Json(3)})
        check(document_problems(other,*assets).size() == 1,"A document of the wrong type");
}

// What a drive shows and where it goes. The trace of a tape also covers the
// text of the scenario, which differs here on purpose.
std::pair<std::uint32_t,Json> behaviour(const Json& scene, const Assets& assets, const Camera& renderer) {
    Lockstep drive(scene,assets,renderer,{{160,120,.8},false});
    std::uint32_t image = 2166136261u;
    const auto look = [&] {
        for (unsigned char byte : *drive.respond(R"({"type":"observe"})").image) image = (image^byte)*16777619u;
    };
    look();
    std::size_t at = 0;
    for (const char* motion : {"forward","reverse","forward"}) {
        drive.respond(Json{{"type","act"},{"frameIndex",at},{"steps",40},{"motion",motion},{"steering",.6},{"throttle",.8}}.dump());
        at += 40;
        look();
    }
    auto way = drive.tape().evaluator();
    way.erase("trace32");
    return {image,way};
}

// Leaving a field out and giving the default from the reference is the same.
void defaults(const Assets& assets, const Camera& renderer) {
    auto scene = furnished();
    scene["spawn"] = {{"x",0},{"z",1},{"headingRadians",-1.9}};
    int compared = 0;
    const auto compare = [&](const Json& base, const std::string& at, const FieldGroup& group) {
        const auto plain = behaviour(base,assets,renderer);
        auto full = base;
        for (const auto& field : group) {
            if (field.required() || !*field.usual || base[Json::json_pointer(at)].contains(field.name)) continue;
            full[Json::json_pointer(at)][field.name] = Json::parse(field.usual);
            check(behaviour(full,assets,renderer) == plain,"The default of "+at+"/"+field.name+" is not what the loader takes");
            ++compared;
        }
    };
    auto bare = scene;
    bare.erase("fidelity");
    bare["map"].erase("light");
    bare["map"].erase("floorMaterial");
    bare["fidelity"] = Json::object();
    compare(bare,"/fidelity",scenario::fidelity);
    compare(bare,"/map",scenario::map);
    compare(bare,"/camera",scenario::camera);
    auto rc = bare;
    rc["fidelity"] = {{"driveModel","rc"},{"rc",Json::object()}};
    compare(rc,"/fidelity/rc",scenario::rc);
    auto lit = bare;
    lit["map"]["light"] = {{"ambient",.4},{"directionals",Json::array({Json::object()})},
                           {"points",Json::array({{{"position",{{"x",.5},{"y",1.5},{"z",0}}}}})}};
    compare(lit,"/map/light",scenario::light);
    compare(lit,"/map/light/directionals/0",scenario::directional);
    compare(lit,"/map/light/points/0",scenario::point);
    check(compared >= 27,"Only "+std::to_string(compared)+" defaults compared");
}

void patches(const Assets& assets) {
    const auto scene = furnished();
    const auto changed = varied_scene(scene,{{"map",{{"obstacles",{{"crate",{{"x",.8}}}}},
        {"instances",{{"cone",{{"motion",{{"massKg",1}}}}},{"chair",{{"remove",true}}}}}}}});
    auto expected = scene;
    expected["map"]["obstacles"][4]["x"] = .8;
    expected["map"]["instances"][0]["motion"]["massKg"] = 1;
    expected["map"]["instances"].erase(1);
    check(changed == expected && Json::diff(scene,changed).size() == 3,"A patch by ID changed something else");
    // Lists still go in as a whole, and what follows then applies to those.
    const auto replaced = varied_scene(varied_scene(scene,{{"map",{{"obstacles",{box("new",0,0,1,1,1,0)}}}}}),
                                       {{"map",{{"obstacles",{{"new",{{"height",2}}}}}}}});
    check(replaced.at("map").at("obstacles") == Json::array({box("new",0,0,1,1,2,0)}),"A replaced list");

    const auto refuse = [&](const std::string& reason, const Json& patch) { rejects(reason,[&] { varied_scene(scene,patch); }); };
    const auto obstacles = [](const Json& change) { return Json{{"map",{{"obstacles",change}}}}; };
    refuse("map.obstacles has no object called crat. It has wall-north, wall-south, wall-west, wall-east, crate",obstacles({{"crat",{{"x",1}}}}));
    refuse("must be an object with the fields to change",obstacles({{"crate",3}}));
    refuse("cannot rename map.obstacles.crate",obstacles({{"crate",{{"id","box"}}}}));
    refuse("with {\"remove\": true} and no other field",obstacles({{"crate",{{"remove",true},{"x",1}}}}));
    refuse("with {\"remove\": true} and no other field",obstacles({{"crate",{{"remove",false}}}}));
    refuse("is a list without IDs",{{"map",{{"light",{{"directionals",{{"0",{{"intensity",1}}}}}}}}}});
    refuse("cannot contain null",obstacles({{"crate",nullptr}}));
    auto twins = scene;
    twins["map"]["obstacles"].push_back(box("crate",-1,-1,.2,.2,.2,0));
    rejects("Two objects in map.obstacles are called crate",[&] { varied_scene(twins,obstacles({{"crate",{{"x",1}}}})); });
    rejects("is empty",[&] { varied_scene(empty_room("x"),{{"map",{{"instances",{{"a",{{"x",1}}}}}}}}); });

    // One factor moves the crate and another one takes it away.
    const auto plan = [](const std::string& a, const std::string& b) {
        return read_plan(R"({"version":1,"maps":{"room":"r.json"},"factors":{"place":{"left":{"patch":)"+a+R"(}},"with":{"no":{"patch":)"+b+"}}}}","");
    };
    const std::string left = R"({"map":{"obstacles":{"crate":{"x":1}}}})";
    check(plan_cases(plan(left,R"({"map":{"obstacles":{"shelf":{"remove":true}}}})"),Design::combinations,9).size() == 1,"Two objects in two factors");
    check(plan_cases(plan(left,R"({"map":{"obstacles":{"remove":{"x":1}}}})"),Design::combinations,9).size() == 1,"A valid ID called remove");
    rejects("both set map.obstacles.crate",[&] { plan_cases(plan(left,R"({"map":{"obstacles":{"crate":{"remove":true}}}})"),Design::combinations,9); });
    rejects("both set map.obstacles.crate.x",[&] { plan_cases(plan(left,left),Design::combinations,9); });
    rejects("both set map.obstacles",[&] { plan_cases(plan(left,R"({"map":{"obstacles":[]}})"),Design::combinations,9); });
    check(World(changed,assets).configuration.map->objects.size() == 6,"The patched room");
}

void new_maps(const Assets& assets, const Camera& renderer, const fs::path& maps, const fs::path& work) {
    for (const auto& [columns,rows] : {std::pair{6.,6.},{1.,1.},{2.5,9.},{40.,3.}}) {
        const auto checked = check_case(empty_room("fresh",columns,rows),Json::object(),{160,120,.8},assets,renderer);
        check(checked.report.at("status") != "error","A new room of "+std::to_string(columns)+": "+checked.report.dump());
        if (columns == 6) check(checked.report.at("status") == "ok","A new room starts with a warning: "+checked.report.dump());
    }
    rejects("map.rows must be a number from 1 to 1000 U, not 0.5",[&] { World(empty_room("x",3,.5),assets); });

    // The car of any map, in another one.
    const auto room = empty_room("room");
    for (const char* name : {"room-run6","studio","switchyard"}) {
        auto source = read_json(maps/(std::string(name)+".json"));
        source["fidelity"] = {{"driveModel","rc"},{"rc",{{"drag",2}}},{"startupLagMs",80},{"raisedFloor",true},{"floorTexture","carpet"}};
        auto target = room;
        target["camera"]["fisheyeFovDegrees"] = 120;
        target["fidelity"]["rc"] = {{"acceleration",9}};
        const auto mixed = varied_scene(target,car_patch(source));
        const auto a = load_configuration(source,*assets), b = load_configuration(mixed,*assets);
        check(b.vehicle.radius == a.vehicle.radius && b.vehicle.speed == a.vehicle.speed && b.vehicle.wheelbase == a.vehicle.wheelbase &&
              b.fps == a.fps && b.camera_height == a.camera_height && b.projection.pitch_down == a.projection.pitch_down &&
              b.projection.fisheye_fov_degrees == 0 && b.projection.vertical_fov_degrees == a.projection.vertical_fov_degrees &&
              b.fidelity.drive_model == "rc" && b.fidelity.rc.drag == 2 && b.fidelity.rc.acceleration == 5 &&
              b.fidelity.startup_lag_ms == 80 && !b.fidelity.raised_floor && b.fidelity.floor_texture == "wood" &&
              mixed.at("map") == target.at("map") && mixed.at("spawn") == target.at("spawn"),"The car of "+std::string(name));
    }

    const auto write = [&](const std::string& text) {
        std::ofstream(work/"scene.json",std::ios::binary) << text;
        return read_scene(work/"scene.json");
    };
    check(write(scene_text(furnished())) == furnished(),"A scenario changes on its way through a file");
    rejects("NUL in scene.json",[&] { write(scene_text(furnished())+'\0'+"{}"); });
    rejects("scene.json sets the field x twice in one object",[&] { write(R"({"spawn":{"x":1,"z":0,"x":2}})"); });
    rejects("scene.json: ",[&] { write("{\"a\":"); });
    rejects("nested too deeply",[&] { write(std::string(40,'[')+std::string(40,']')); });
    rejects("larger than 1 MiB",[&] { write("\""+std::string(1<<20,'a')+"\""); });
    rejects("Cannot open JSON file: nowhere.json",[&] { read_scene(work/"nowhere.json"); });
}

void layouts(const Assets& assets, const fs::path& maps) {
    for (const char* name : {"studio","room-run6","switchyard","showcase","showcase-boxes","chaser-depth-obstacles"}) {
        const auto scene = read_json(maps/(std::string(name)+".json"));
        const World world(scene,assets);
        const auto& map = *world.configuration.map;
        check(map_notes(scene,map).empty(),"A note about the bundled map "+std::string(name));
        for (const auto& placed : placed_objects(scene,map)) {
            check(scene.at("map").at(placed.list).at(placed.index).at("id") == placed.object->id,"An object of another entry");
            // Everything that can touch the car lies in the box.
            const auto corners = placed.corners();
            const auto inside = [&](Vec p) {
                for (int i=0;i<4;++i) {
                    const Vec a = corners[i], b = corners[(i+1)%4];
                    if ((b.x-a.x)*(p.z-a.z)-(b.z-a.z)*(p.x-a.x) < -1e-9) return false;
                }
                return true;
            };
            for_each_solid(*placed.object,[&](const ObjectInstance&, const Solid& solid) {
                if (solid.bottom < plan_cut) check(inside(solid.pose.position),"A solid of "+placed.object->id+" lies outside its outline");
            });
        }
    }
    // A thin leg that leans to the south, on a part that is turned to the left.
    VisualPart leg;
    leg.offset = {1,.5,2};
    leg.width = leg.depth = .001;
    leg.height = 2;
    leg.pitch = .5;
    leg.rotation = 1;
    const auto leaning = part_box(leg);
    const double reach = 2*std::sin(.5);
    check(std::abs(leaning.high.x-(1+reach*std::sin(1))) < .002 && std::abs(leaning.high.z-(2+reach*std::cos(1))) < .002 &&
          std::abs(leaning.low.x-1) < .002 && std::abs(leaning.high.y-(.5+2*std::cos(.5))) < .002,"Box of a leaning part");

    const auto studio = World(read_json(maps/"studio.json"),assets);
    for (const auto& object : studio.configuration.map->objects)
        if (object.id == "brick") check(object_box(*object.asset).high.z-object_box(*object.asset).low.z < 1,"The ceiling belongs to the plan of a wall");

    const auto notes = [&](const Json& scene) {
        std::string text;
        for (const auto& note : map_notes(scene,*load_configuration(scene,*assets).map)) text += note.code+": "+note.message+"\n";
        return text;
    };
    auto odd = furnished();
    odd["map"]["obstacles"].push_back(box("crate",9,0,.5,.5,.5,0));
    odd["map"]["obstacles"].push_back(box("crate",0,-7,.5,.5,.5,0));
    check(notes(odd) == "names: Two objects are called crate. A patch cannot tell them apart\n"
                        "outside: crate, crate lie outside the room, where the car cannot go\n","Notes: "+notes(odd));
    auto edge = furnished();
    edge["map"]["obstacles"].push_back(box("sill",2.75,0,.5,.5,.5,0)); // touches the edge from outside
    check(notes(edge).empty(),"A note about something at the edge");

    const auto placed = [&](const Json& a, const Json& b) {
        auto scene = empty_room("overlap",5,5);
        scene["map"]["obstacles"] = {a,b};
        const auto map = load_configuration(scene,*assets).map;
        return overlap(map->objects[0],map->objects[1]);
    };
    check(placed(box("a",0,0,1,1,1,0),box("b",.9,0,1,1,1,0)) && !placed(box("a",0,0,1,1,1,0),box("b",1,0,1,1,1,0)) &&
          !placed(box("a",0,0,1,1,1,pi/4),box("b",1.3,0,1,1,1,0)) && placed(box("a",0,0,1,1,1,pi/4),box("b",1.1,0,1,1,1,0)),"Overlaps");
}

// The plan shows an object exactly where the car runs into it.
void plans(const Assets& assets, const Camera& renderer, const fs::path& maps) {
    auto scene = empty_room("plan",5,4);
    scene["fidelity"]["floorTexture"] = "plain";
    scene["materials"]["floor"] = {90,90,90};
    scene["materials"]["obstacle"] = {20,60,250};
    scene["map"]["obstacles"] = {box("a",-1.2,.3,.9,.4,.02,.4),box("b",1.1,-.8,.5,1.1,.02,-.9)};
    const auto map = load_configuration(scene,*assets).map;
    const ImageSize size{500,400};
    const PlanView view{{.1,-.2},5};
    static const std::atomic_bool keep{false}, obsolete{true};
    const auto picture = plan_picture(*renderer,*map,view,size,keep);
    check(picture && !plan_picture(*renderer,*map,view,size,obsolete),"An obsolete picture");
    int solid = 0, open = 0;
    for (int y=0;y<size.height;++y)
        for (int x=0;x<size.width;++x) {
            const Vec p{view.center.x+(x+.5-size.width/2.)*view.width/size.width,view.center.z+(y+.5-size.height/2.)*view.width/size.width};
            // How far inside a footprint this pixel lies.
            double inside = -1;
            for_each_solid(*map,[&](const ObjectInstance&, const Solid& s) {
                const Vec q = rotate({p.x-s.pose.position.x,p.z-s.pose.position.z},std::cos(s.pose.rotation),-std::sin(s.pose.rotation));
                inside = std::max(inside,std::min(s.shape.width/2-std::abs(q.x),s.shape.depth/2-std::abs(q.z)));
            });
            const auto* pixel = &picture->rgb[3*(std::size_t(y)*size.width+x)];
            const bool blue = pixel[2] > pixel[0]+40;
            if (inside > .012) { ++solid; check(blue,"The plan misses a solid at "+std::to_string(x)+", "+std::to_string(y)); }
            if (inside < -.012) { ++open; check(!blue,"The plan shows a solid that is not there"); }
        }
    check(solid > 8000 && open > 100000,"Too little to compare");

    const auto studio = load_configuration(read_json(maps/"studio.json"),*assets);
    const auto whole = labelled_plan(*renderer,studio,300);
    check(whole.size.width == 300 && whole.size.height == 276,"Shape of a labelled plan");
    for (const char* name : {"studio-sofa","diamond-rug","pit-wall"}) {
        const auto object = object_picture(*renderer,*assets,name,{80,60},keep);
        std::size_t bright = 0;
        for (std::size_t i=0;i<object->rgb.size();i+=3) bright += std::abs(int(object->rgb[i])-int(object->rgb[0])) > 25;
        check(bright > 200,std::string("Nothing to see of ")+name);
    }

    std::atomic_int made{0};
    {
        Newest<int,int> worker([&](const int& request, const std::atomic_bool& stop) -> std::optional<int> {
            while (request == 1 && !stop) std::this_thread::yield();
            return request == 1 ? std::nullopt : std::optional(++made);
        });
        worker.request(1);
        worker.request(2,true);
        while (worker.busy() && !made) std::this_thread::yield();
        std::optional<int> result;
        while (!(result = worker.take())) std::this_thread::yield();
        check(*result == 1 && !worker.busy(),"The newest request");
        worker.request(1); // given up at the end
    }
    Newest<int,int> failing([](const int&, const std::atomic_bool&) -> std::optional<int> { throw std::runtime_error("no picture"); });
    failing.request(1);
    rejects("no picture",[&] { while (!failing.take()) std::this_thread::yield(); });
}
}

int main(int argc, char** argv) {
    const auto work = fs::temp_directory_path()/("native-map-"+new_epoch());
    try {
        if (argc != 3) throw std::invalid_argument("Expected a map and the asset directory");
        fs::create_directory(work);
        const auto maps = fs::path(argv[1]).parent_path();
        const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        const Camera renderer = make_renderer("software");
        fields(assets);
        defaults(assets,renderer);
        patches(assets);
        new_maps(assets,renderer,maps,work);
        layouts(assets,maps);
        plans(assets,renderer,maps);
        fs::remove_all(work);
        std::cout << "Fields, defaults, patches, new maps, layouts and plans agree\n";
    } catch (const std::exception& error) {
        fs::remove_all(work);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
