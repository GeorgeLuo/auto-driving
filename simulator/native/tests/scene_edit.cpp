// Editing a scenario: values in the units that people see, refused mistakes,
// undo, placing objects, and files that are never lost.
#include "lab/files.hpp"
#include "lab/lockstep.hpp"
#include "lab/scene.hpp"
#include "lab/scene_edit.hpp"
#include "lab/scene_file.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
using Assets = std::shared_ptr<const AssetCatalog>;
using Panel = SceneEdit::Panel;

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

SceneEdit::Setting setting(const SceneEdit& edit, Panel panel, const std::string& label, std::optional<std::size_t> object = {}) {
    for (auto& entry : edit.settings(panel,object)) if (entry.label == label) return entry;
    throw std::runtime_error("No setting called "+label);
}

std::size_t named(const SceneEdit& edit, const std::string& id) {
    for (std::size_t i=0;i<edit.objects().size();++i) if (edit.objects()[i].object->id == id) return i;
    throw std::runtime_error("No object called "+id);
}

// Where two documents differ, such as "/vehicle/radius".
std::vector<std::string> changes(const Json& a, const Json& b) {
    std::vector<std::string> paths;
    for (const auto& change : Json::diff(a,b)) paths.push_back(change.at("path"));
    return paths;
}
using Paths = std::vector<std::string>;

void values(const Assets& assets) {
    SceneEdit edit(empty_room("values"),assets);
    const auto before = edit.document();
    const auto enter = [&](Panel panel, const char* label, const std::string& text, std::optional<std::size_t> object = {}) {
        edit.enter(setting(edit,panel,label,object),text);
    };
    // Lengths, angles and speeds as shown, and nothing else changes.
    enter(Panel::car,"Length","0.4");
    check(std::abs(edit.configuration().vehicle.radius-.4*.26/.47) < 1e-12 && changes(before,edit.document()) == Paths{"/vehicle/radius"} &&
          edit.text(setting(edit,Panel::car,"Length")) == "0.4 U","Length of the car");
    enter(Panel::car,"Steering lock","30");
    check(std::abs(edit.configuration().vehicle.max_steering_angle-pi/6) < 1e-12 && edit.text(setting(edit,Panel::car,"Steering lock")) == "30 deg" &&
          edit.exact(setting(edit,Panel::car,"Steering lock")) == "30","Steering in degrees");
    enter(Panel::car,"Full speed","1.5");
    check(std::abs(edit.configuration().vehicle.speed*60-1.5) < 1e-12,"Speed per second");
    enter(Panel::camera,"Tilt down","-5");
    enter(Panel::camera,"Dark corners",".25");
    check(edit.document().at("camera").at("vignette") == .25,"A number without its zero");
    enter(Panel::room,"Illuminance","500");
    check(edit.document().at("map").at("light").at("lux").dump() == "500","A whole number became another");
    enter(Panel::camera,"Height","0.21");
    enter(Panel::room,"Name","values-2");
    enter(Panel::room,"Wall color","10, 20 30");
    enter(Panel::room,"Raised pad","yes");
    check(edit.document().at("materials").at("wall") == Json({10,20,30}) && edit.configuration().fidelity.raised_floor &&
          edit.document().at("camera").at("height") == .21 && edit.document().at("scenarioId") == "values-2","Typed values");

    // Mistakes name the limits in shown units and leave everything as it was.
    const auto good = edit.document();
    const auto refuse = [&](const std::string& reason, Panel panel, const char* label, const std::string& text) {
        rejects(reason,[&] { enter(panel,label,text); });
        check(edit.document() == good,"A refused value changed the scenario");
    };
    refuse("Steering lock takes a number from 0 to 70 deg",Panel::car,"Steering lock","71");
    refuse("Steering lock takes a number from 0 to 70 deg",Panel::car,"Steering lock","-1");
    refuse("Length takes a number from 0.0018077 to 18.0769 U",Panel::car,"Length","0");
    for (const char* text : {"0.4 m","0,4","nan","inf","--1"," 1","0x10","."}) refuse("Length takes a number",Panel::car,"Length",text);
    refuse("Length takes a number",Panel::car,"Length","");
    refuse("Height takes a number from 0.001 to 10 U",Panel::camera,"Height","1e9");
    refuse("Texture seed takes a whole number from 0 to 4294967295",Panel::room,"Texture seed","1.5");
    refuse("Wall color takes red, green and blue from 0 to 255",Panel::room,"Wall color","1, 2, 256");
    refuse("Wall color takes",Panel::room,"Wall color","");
    refuse("Drive takes one of ideal rc",Panel::car,"Drive","diesel");
    refuse("Floor takes a name from its list",Panel::room,"Floor","lava");
    refuse("Name takes a name",Panel::room,"Name","");
    refuse("must be 0 or from 40 to 170 deg",Panel::camera,"Fisheye lens","20");
    refuse("must lie at least 0.001 U beyond camera.near",Panel::camera,"Sees up to","0.03");
    enter(Panel::car,"Steering lock","70");
    enter(Panel::camera,"Tilt down",edit.limits(setting(edit,Panel::camera,"Tilt down")).substr(5,8));

    // Floors are one choice for people, and two fields in the document.
    enter(Panel::room,"Floor","oiled-oak");
    check(edit.configuration().map->floor_material == "oiled-oak" && edit.document().at("fidelity").at("floorTexture") == "map","Named floor");
    enter(Panel::room,"Floor","carpet");
    check(edit.configuration().fidelity.floor_texture == "carpet" && edit.text(setting(edit,Panel::room,"Floor")) == "carpet" &&
          edit.document().at("map").at("floorMaterial") == "oiled-oak","Floor look");
}

void steps(const Assets& assets) {
    SceneEdit edit(empty_room("steps"),assets);
    const auto step = [&](Panel panel, const char* label, int by) { return edit.step(setting(edit,panel,label),by); };
    const auto text = [&](Panel panel, const char* label) { return edit.text(setting(edit,panel,label)); };
    step(Panel::camera,"Height",1);
    check(text(Panel::camera,"Height") == "0.17 U","Next multiple");
    step(Panel::car,"Length",1);
    check(text(Panel::car,"Length") == "0.48 U","From between two multiples");
    for (int i=0;i<12;++i) step(Panel::car,"Heading",1);
    check(text(Panel::car,"Heading") == "90 deg","A full half turn: "+text(Panel::car,"Heading"));
    for (int i=0;i<7;++i) step(Panel::car,"Heading",1);
    check(text(Panel::car,"Heading") == "-165 deg","Past south: "+text(Panel::car,"Heading"));
    step(Panel::camera,"Fisheye lens",1);
    check(text(Panel::camera,"Fisheye lens") == "40 deg" && step(Panel::camera,"Fisheye lens",1),"First fisheye lens");
    step(Panel::camera,"Fisheye lens",-1); step(Panel::camera,"Fisheye lens",-1);
    check(text(Panel::camera,"Fisheye lens") == "none" && !step(Panel::camera,"Fisheye lens",-1),"No lens in between");
    for (int i=0;i<30;++i) step(Panel::camera,"Dark corners",1);
    check(text(Panel::camera,"Dark corners") == "1" && !step(Panel::camera,"Dark corners",1),"Stops at the limit");
    step(Panel::car,"Drive",1);
    check(edit.configuration().fidelity.drive_model == "rc" && text(Panel::car,"Full speed") == "2.22 U/s" && step(Panel::car,"Grip in turns",-1),"RC settings");
    step(Panel::room,"Wall color",1);
    step(Panel::room,"Wall color",1);
    check(text(Panel::room,"Wall color") == "254, 251, 243" && step(Panel::room,"Wall color",1) && !step(Panel::room,"Wall color",1),"Lighter");

    // A held key is one change for undo, and two presses are two.
    const auto before = edit.document();
    const auto height = setting(edit,Panel::camera,"Height");
    for (int i=0;i<5;++i) edit.step(height,1,true);
    edit.settle();
    check(edit.undo() && edit.document() == before && edit.redo() && text(Panel::camera,"Height") == "0.22 U" && edit.undo(),"Undo a held key");
    edit.step(height,1);
    edit.step(height,1);
    check(edit.undo() && text(Panel::camera,"Height") == "0.18 U" && edit.can_redo(),"Undo one press");
    edit.step(setting(edit,Panel::camera,"Tilt down"),1);
    check(!edit.can_redo() && !edit.redo(),"Redo after another change");
}

// Every setting of every bundled map can go up and down and be typed again.
void bundled(const Assets& assets, const fs::path& maps) {
    int count = 0;
    for (const auto& entry : fs::directory_iterator(maps)) {
        const auto document = read_scene(entry.path());
        SceneEdit edit(document,assets);
        check(edit.fit().fits && !edit.modified() && edit.fit().gap > 0,"A bundled map in the editor");
        std::vector<std::pair<Panel,std::optional<std::size_t>>> pages{{Panel::room,{}},{Panel::car,{}},{Panel::camera,{}}};
        for (std::size_t i=0;i<edit.objects().size();i+=5) pages.push_back({Panel::object,i});
        for (const auto& [panel,object] : pages) {
            edit.facts(panel,object);
            for (const auto& item : edit.settings(panel,object)) {
                check(!edit.text(item).empty() && *item.field->about,"An empty setting: "+item.label);
                if (item.field->type == FieldType::text && edit.names(item).empty()) continue;
                for (int by : {1,-1}) {
                    try { edit.step(item,by); }
                    catch (const DocumentError& error) { check(item.label == "Movable",item.label+": "+error.what()); }
                    while (edit.undo()) {}
                    check(edit.document() == document,"Undo after "+item.label);
                }
                ++count;
            }
        }
    }
    check(count > 300,"Too few settings: "+std::to_string(count));
}

void objects(const Assets& assets) {
    SceneEdit edit(empty_room("objects",6,6),assets);
    const auto crate = edit.add_box({0,2.1}); // where the car stands
    check(edit.fit().fits && edit.objects()[crate].object->id == "box" && edit.fit().nearest != "","A new box blocks the car");
    const auto sofa = edit.add_object("studio-sofa",{0,0});
    const auto again = edit.duplicate(sofa);
    check(edit.objects()[again].object->id == "studio-sofa-2" && edit.objects()[edit.duplicate(again)].object->id == "studio-sofa-3","Names of copies");
    for (std::size_t i=0;i<edit.objects().size();++i)
        for (std::size_t j=i+1;j<edit.objects().size();++j) {
            const auto wall = [&](std::size_t k) { return edit.entry(k).value("boundary",false); };
            check((wall(i) && wall(j)) || !overlap(*edit.objects()[i].object,*edit.objects()[j].object),
                  edit.objects()[i].object->id+" stands in "+edit.objects()[j].object->id);
        }
    check(edit.fit().fits,"Added objects block the car");

    // Drag it into the car and out again. Only then does the car fit.
    const auto box = named(edit,"box");
    const auto place = edit.objects()[box].object->pose.position;
    const auto start = edit.spawn().position;
    const auto steps = [&](Vec to) { for (int i=1;i<=4;++i) edit.move(box,{place.x+(to.x-place.x)*i/4,place.z+(to.z-place.z)*i/4},true); };
    steps(start);
    check(!edit.fit().fits && edit.fit().in_the_way == "box","The car fits in a box");
    edit.settle();
    check(edit.undo() && edit.fit().fits && edit.objects()[box].object->pose.position.x == place.x,"Undo a drag");
    SceneEdit calm(edit.document(),assets);
    for (double x : {.5,1.,.5}) calm.move(box,{place.x+x-.5,place.z},true);
    check(calm.can_undo(),"A drag in progress");
    calm.settle();
    check(!calm.can_undo() && calm.objects()[box].object->pose.position.x == place.x,"A drag back to its start is a change");

    const auto facts = [&] { return edit.facts(Panel::object,box); };
    edit.move(box,edit.objects()[sofa].object->pose.position,false);
    check(facts().size() == 2 && facts()[1] == "Stands in studio-sofa","Two objects in one place");
    edit.undo();
    check(facts() == std::vector<std::string>{"0.6 x 0.4 x 0.4 U, solid"} && edit.facts(Panel::object,0).size() == 1,"Facts of a box and a wall");

    edit.turn(box,pi/2,false);
    edit.resize(box,{1,1},.5,.3,false);
    edit.turn_car(7,false);
    const auto sized = edit.entry(box);
    check(sized.at("width") == .5 && sized.at("depth") == .3 && sized.at("x") == 1 && std::abs(edit.document().at("spawn").at("headingRadians").get<double>()-7+2*pi) < 1e-6,"Handles");
    rejects("must be a number from 0.001 to 2000 U, not 0.0",[&] { edit.resize(box,{1,1},0,.3,false); });
    check(edit.entry(box) == sized,"A refused size");
    const auto found = edit.object_at({1,1},0);
    check(found && edit.objects()[*found].object->id == "box" && !edit.object_at({2.5,2.5},0),"Object at a point");
    SceneEdit stacked(empty_room("stacked",6,6),assets);
    const auto ball = stacked.add_object("studio-ball",{0,0}), rug = stacked.add_object("diamond-rug",{0,0});
    check(stacked.object_at({0,0},0) == ball && stacked.object_at({.5,.3},0) == rug,"A rug hides the ball on it");
    SceneEdit full(empty_room("full",2.5,2),assets);
    const auto only = full.add_object("studio-sofa",{0,0}), second = full.duplicate(only);
    check(full.objects()[only].object->pose.position.x != full.objects()[second].object->pose.position.x,"A copy hides its source");

    const auto enter = [&](const char* label, const std::string& text) { edit.enter(setting(edit,Panel::object,label,named(edit,"studio-sofa")),text); };
    enter("Material","walnut");
    enter("Color","10, 20, 30");
    rejects("needs an object with 1 to 32 collision solids",[&] {
        const auto lamp = edit.add_object("diamond-rug",{0,0});
        edit.enter(setting(edit,Panel::object,"Movable",lamp),"yes");
    });
    enter("Movable","yes");
    enter("Mass","4");
    auto entry = edit.entry(named(edit,"studio-sofa"));
    check(entry.at("material") == "walnut" && entry.at("motion") == Json({{"massKg",4},{"friction",.5}}),"Options of an object");
    enter("Material","as made"); enter("Color",""); enter("Movable","no");
    entry = edit.entry(named(edit,"studio-sofa"));
    check(!entry.contains("material") && !entry.contains("color") && !entry.contains("motion"),"Back to the object as made: "+entry.dump());
    rejects("Another object is called box",[&] { enter("Name","box"); });
    enter("Object","dining-chair");
    enter("Name","chair");
    const auto count = edit.objects().size();
    edit.remove(named(edit,"chair"));
    check(edit.objects().size() == count-1 && edit.undo() && edit.objects().size() == count,"Delete and undo");

    // Walls move with the edge of the room, and nothing else does.
    SceneEdit room(empty_room("walls",4,4),assets);
    const auto inner = room.add_box({1,-1});
    const auto before = room.entry(inner);
    room.enter(setting(room,Panel::room,"Width"),"7");
    room.enter(setting(room,Panel::room,"Depth"),"3.5");
    auto expected = empty_room("walls",7,3.5).at("map").at("obstacles");
    auto walls = room.document().at("map").at("obstacles");
    walls.erase(4);
    check(room.document().at("map").at("obstacles").at(4) == before && walls.size() == expected.size(),"Resizing moved a box");
    for (std::size_t i=0;i<4;++i)
        for (const char* key : {"x","z","width","depth"})
            check(std::abs(walls[i].at(key).get<double>()-expected[i].at(key).get<double>()) < 1e-9,"Wall "+std::to_string(i)+" "+key);
    check(!room.fit().fits || room.document().at("spawn") == empty_room("walls",4,4).at("spawn"),"Resizing moved the car");

    // A map without any list of its own kind.
    auto bare = empty_room("bare");
    bare["map"].erase("instances");
    SceneEdit sparse(bare,assets);
    sparse.add_object("slalom",{1,1});
    check(sparse.undo() && !sparse.document().at("map").contains("instances"),"An empty list stayed behind");
    sparse.add_object("slalom",{1,1});
    check(sparse.document().at("map").at("instances").size() == 1,"The first instance");
}

void files(const Assets& assets, const fs::path& maps, const fs::path& work) {
    const auto directory = work/"maps";
    SceneFile file(directory,maps);
    const auto original = read_recording_file<std::string>(maps/"studio.json",1<<20);
    auto copy = file.open(maps/"studio.json");
    check(copy.at("scenarioId") == "studio-copy" && !file.path(),"A bundled map opens for writing");
    copy["scenarioId"] = "studio";
    check(copy == read_scene(maps/"studio.json"),"A copy differs from its original");
    // The same content elsewhere is still an original.
    fs::create_directories(directory);
    fs::copy_file(maps/"studio.json",work/"mine.json");
    SceneFile other(directory,maps);
    check(other.open(work/"mine.json").at("scenarioId") == "mine-copy" && !other.path(),"A copied original opens for writing");

    SceneEdit edit(file.open(maps/"studio.json"),assets);
    const auto sofa = named(edit,"sofa");
    edit.move(sofa,{2.5,.1},false);
    check(edit.modified(),"An edit is not noticed");
    const auto path = file.save(edit.document());
    edit.mark_saved();
    check(path == directory/"studio-copy.json" && !edit.modified() && read_scene(path) == edit.document() &&
          read_recording_file<std::string>(maps/"studio.json",1<<20) == original,"Saving a copy");
    check(Json::diff(copy,edit.document()).size() == 3,"The copy changed more than its name and place");

    // Save again, reopen, and go on where it was.
    edit.move(sofa,{2.4,.1},false);
    check(file.save(edit.document()) == path && file.saved() == std::vector<fs::path>{path},"Saving in place");
    SceneFile reopened(directory,maps);
    check(reopened.open(path) == edit.document() && *reopened.path() == fs::canonical(path),"Reopening");

    // Only the bytes actually parsed can authorize a save. A reformat is
    // also someone else's change, even though the two documents compare equal.
    const auto reformatted = edit.document().dump();
    write_recording_file(path,reformatted);
    rejects("has changed on disk",[&] { reopened.save(edit.document()); });
    check(read_recording_file<std::string>(path,1<<20) == reformatted,"Overwrote reformatted JSON");

    // Someone else wrote to it in the meantime.
    const auto theirs = scene_text(varied_scene(edit.document(),{{"fps",30}}));
    write_recording_file(path,theirs);
    edit.move(sofa,{2.3,.1},false);
    rejects("studio-copy.json has changed on disk",[&] { file.save(edit.document()); });
    check(read_recording_file<std::string>(path,1<<20) == theirs,"Overwrote the work of someone else");
    edit.enter(setting(edit,Panel::room,"Name"),"studio-mine");
    const auto second = file.save(edit.document());
    check(second.filename() == "studio-mine.json" && read_recording_file<std::string>(path,1<<20) == theirs && file.saved().size() == 2,"Saving under another name");
    edit.enter(setting(edit,Panel::room,"Name"),"studio-copy");
    rejects("There already is a studio-copy.json",[&] { file.save(edit.document()); });
    for (const std::string& name : {std::string("a/b"),std::string(".."),std::string(".hidden"),std::string("a b"),std::string(),std::string(101,'a')}) {
        auto named = edit.document();
        named["scenarioId"] = name;
        rejects("work as a file name",[&] { file.save(named); });
    }
    fs::remove(second);
    edit.enter(setting(edit,Panel::room,"Name"),"studio-mine");
    rejects("has changed on disk",[&] { file.save(edit.document()); });
    check(file.free_name("studio-copy") == "studio-copy-2" && file.free_name("new") == "new","Free names");

    // A tape or a list is not a scenario.
    write_recording_file(work/"tape.json",std::string("{\"schemaVersion\":1,\"configuration\":{}}"));
    write_recording_file(work/"list.json",std::string("[]"));
    for (const char* name : {"tape.json","list.json"}) rejects("is not a scenario",[&] { other.open(work/name); });
    for (const auto& entry : fs::recursive_directory_iterator(work))
        check(entry.path().filename().string().rfind(".saving",0) != 0,"A stage was left behind");
}

// Edit a scene and its car once, save and reopen them. The drive then repeats
// exactly, and one changed factor leaves everything else as it was.
void one_factor(const Assets& assets, const fs::path& maps, const fs::path& work) {
    SceneFile file(work/"runs",maps);
    file.begin("bay");
    SceneEdit edit(empty_room("bay",5,5),assets);
    edit.move(edit.add_box({.5,-.5}),{.55,-.2},false);
    edit.add_object("slalom",{-1,.5});
    edit.enter(setting(edit,Panel::car,"Length"),"0.4");
    edit.enter(setting(edit,Panel::camera,"Height"),"0.2");
    const auto path = file.save(edit.document());
    const auto scene = read_scene(path);

    const std::shared_ptr<const Renderer> renderer = make_renderer("software");
    const auto drive = [&](const Json& scene) {
        Lockstep session(scene,assets,renderer,{{160,120,.8},false});
        std::vector<std::vector<unsigned char>> images;
        for (std::size_t at=0;at<80;at+=20) {
            images.push_back(*session.respond(R"({"type":"observe"})").image);
            session.respond(Json{{"type","act"},{"frameIndex",at},{"steps",20},{"motion","forward"},{"steering",-.1},{"throttle",1}}.dump());
        }
        return std::pair{images,session.tape().evaluator()};
    };
    const auto first = drive(edit.document());
    check(drive(scene) == first && first.second.at("contactLimitedSteps") > 0,"The reopened scene drives differently");
    const Json factor = {{"map",{{"obstacles",{{"box",{{"remove",true}}}}}}}};
    const auto varied = varied_scene(scene,factor);
    check(changes(scene,varied) == Paths{"/map/obstacles/4"},"The factor changed something else");
    const auto second = drive(varied);
    check(second == drive(varied) && second.second.at("contactLimitedSteps") == 0 && second.first != first.first,"The factor makes no difference");
}
}

int main(int argc, char** argv) {
    const auto work = fs::temp_directory_path()/("native-scene-edit-"+new_epoch());
    try {
        if (argc != 3) throw std::invalid_argument("Expected a map and the asset directory");
        fs::create_directory(work);
        const auto maps = fs::path(argv[1]).parent_path();
        const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        values(assets);
        steps(assets);
        bundled(assets,maps);
        objects(assets);
        files(assets,maps,work);
        one_factor(assets,maps,work);
        fs::remove_all(work);
        std::cout << "Values, steps, objects, files and a rerun of an edited scene agree\n";
    } catch (const std::exception& error) {
        fs::remove_all(work);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
