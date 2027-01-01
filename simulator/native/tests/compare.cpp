// The evidence of a policy comparison, what it measures and how it is shown.
#include "lab/clearance.hpp"
#include "lab/comparison_report.hpp"
#include "lab/files.hpp"
#include "lab/floor_plan.hpp"
#include "lab/lockstep.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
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
    throw std::runtime_error("Accepted evidence with this problem: "+reason);
}

struct TempDir {
    fs::path path = fs::temp_directory_path()/("compare-test-"+new_epoch());
    TempDir() { fs::create_directory(path); }
    ~TempDir() { std::error_code ignored; fs::remove_all(path,ignored); }
};

// A crate stands in the way of a car that drives straight on.
Json room(double lux = 300) {
    return {{"scenarioId","compare-room"},{"fps",50},{"spawn",{{"x",0},{"z",2.4},{"headingRadians",-pi/2}}},
            {"map",{{"columns",6},{"rows",7},{"light",{{"lux",lux}}},
                    {"obstacles",{{{"id","crate"},{"x",.1},{"z",.9},{"width",.8},{"depth",.5},{"height",.6},{"rotationRadians",.2},{"boundary",false}}}}}},
            {"vehicle",{{"speedUnitsPerFrame",.04},{"wheelbase",.46},{"radius",.26},{"maxSteeringAngleRadians",.6}}},
            {"camera",{{"height",.18},{"pitchDownRadians",.1},{"verticalFovDegrees",64},{"near",.03},{"far",12},{"barrelDistortion",0},{"vignette",0}}},
            {"materials",{{"floor",{128,120,104}},{"obstacle",{70,110,150}},{"wall",{220,216,204}},{"seed",4u},{"textureScale",1}}}};
}

// Stand-ins for the client's camera digests. The pipe tests exercise real hashes.
std::string marker(const std::string& text) {
    auto value = std::to_string(recording_checksum(text));
    return std::string(64-value.size(),'0')+value;
}

// Makes the files that tools/compare.py makes, with commands chosen here.
class Comparison {
public:
    static constexpr std::size_t decisions = 12, steps = 4;
    TempDir directory;
    Json record;

    Comparison(Assets assets, Camera renderer, std::size_t repeats, const std::vector<std::string>& policies)
        : assets_(std::move(assets)), renderer_(std::move(renderer)) {
        record = {{"schemaVersion",1},{"kind","policy-runs"},{"classification","non-sensor"},{"complete",true},
                  {"schedule",{{"decisions",decisions},{"steps",steps},{"delay",0},{"repeats",repeats}}},{"policies",Json::array()},
                  {"check",{{"reportSha256",marker("check")},{"cases",3},{"unusable",{{{"id","blocked"},{"problems",{"spawn"}}}}},{"selected",Json::array()}}},
                  {"runs",Json::array()}};
        for (const auto& name : policies) record["policies"].push_back({{"name",name},{"file",name+".py"},{"sha256",marker(name)}});
    }

    void start(const std::string& id, const std::string& map, const Levels& levels, const Json& scene) {
        scenes_[id] = scene;
        record["check"]["selected"].push_back({{"id",id},{"map",map},{"levels",levels},{"warnings",Json::array()},{"firstJpegFnv32",1},
                                              {"image",{{"width",80},{"height",60},{"quality",.8},{"rendering","standard"}}}});
    }

    // Steer by the number of the decision. A failure ends the drive after the next image.
    void drive(const std::string& id, const std::string& policy, int repeat, const std::function<double(std::size_t)>& steering,
               std::size_t fail_at = decisions) {
        LockstepOptions options;
        options.image = {80,60,.8};
        Lockstep session(scenes_.at(id),assets_,renderer_,options);
        std::string first, digest;
        for (std::size_t i=0;i<decisions;++i) {
            const auto seen = session.respond(R"({"type":"observe"})");
            if (!i) first = "f"+std::to_string(recording_checksum(*seen.image));
            digest += std::to_string(recording_checksum(*seen.image,std::uint32_t(i)))+"-";
            if (i == fail_at) break;
            session.respond(Json{{"type","act"},{"frameIndex",i*steps},{"steps",steps},{"motion","forward"},
                                 {"steering",steering(i)},{"throttle",.8}}.dump());
        }
        const auto tape = "tapes/"+id+"/"+policy+"-"+std::to_string(repeat)+".json";
        fs::create_directories((directory.path/tape).parent_path());
        session.tape().save(directory.path/tape,Tape::Write::create_new);
        const bool complete = fail_at == decisions;
        Json run = {{"case",id},{"policy",policy},{"repeat",repeat},{"status",complete ? "complete" : "failed"},{"decisions",std::min(fail_at,decisions)},
                    {"firstImageSha256",marker(first)},{"digest",complete ? Json(marker(digest)) : Json()},
                    {"tape",tape},{"log",nullptr},{"trace32",session.tape().evaluator().at("trace32")}};
        if (!complete) run.update({{"stage","policy"},{"reason","ValueError: no idea"}});
        record["runs"].push_back(run);
    }

    PolicyRuns read(const Json& changed = nullptr) const {
        write_recording_file(directory.path/"runs.json",(changed.is_null() ? record : changed).dump());
        return read_policy_runs(directory.path,assets_);
    }

private:
    Assets assets_;
    Camera renderer_;
    std::map<std::string,Json> scenes_;
};

double ahead(std::size_t) { return 0; }
double around(std::size_t i) { return i < 6 ? .9 : -.9; }

// The same commands in a plain loop, without tapes.
MeasuredDrive expected(const Json& scene, const Assets& assets, const std::function<double(std::size_t)>& steering) {
    World world(scene,assets);
    MeasuredDrive drive{Tape(scene),{world.pose.position},{},{},nearest(world).gap};
    for (std::size_t i=0;i<Comparison::decisions*Comparison::steps;++i) {
        world.input = {true,false,steering(i/Comparison::steps),.8};
        const bool before = world.last_step.contact_limited;
        world.step();
        drive.path.push_back(world.pose.position);
        if (world.last_step.contact_limited && !before) drive.contacts.push_back(i+1);
        if (world.last_step.contact_limited && !drive.first_contact) drive.first_contact = world.simulation_time;
        const double gap = world.last_step.contact_limited ? 0 : nearest(world).gap;
        if (gap < drive.closest_gap) { drive.closest_gap = gap; drive.closest_seconds = world.simulation_time; }
    }
    drive.end = world.pose;
    return drive;
}

bool same_path(const std::vector<Vec>& a, const std::vector<Vec>& b) {
    return std::equal(a.begin(),a.end(),b.begin(),b.end(),[](Vec p, Vec q) { return p.x == q.x && p.z == q.z; });
}

void add_drives(Comparison& made, int repeats) {
    made.start("room,light=day","room",{{"light","day"}},room(300));
    made.start("room,light=dusk","room",{{"light","dusk"}},room(40));
    for (const char* id : {"room,light=day","room,light=dusk"})
        for (int repeat=1;repeat<=repeats;++repeat) {
            made.drive(id,"straight",repeat,ahead);
            made.drive(id,"around",repeat,around);
        }
}

void measures(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,2,{"straight","around"});
    add_drives(made,2);
    const auto runs = made.read();
    check(runs.policies == std::vector<std::string>{"straight","around"} && runs.cases.size() == 2 && runs.cases[0].series[1].runs.size() == 2,"Order of drives");
    check(comparison_holds(read_policy_runs(made.directory.path/"",assets)),"Comparison directory with trailing slash");
    const auto a = expected(room(),assets,ahead), b = expected(room(),assets,around);
    check(a.first_contact && !b.first_contact && b.closest_gap > 0,"The room must separate the two policies");
    for (const auto& entry : runs.cases)
        for (std::size_t policy : {0,1})
            for (const auto& run : entry.series[policy].runs) {
                const auto& plain = policy ? b : a;
                check(run.problem.empty() && run.measured,run.problem);
                const auto& seen = *run.measured;
                check(same_path(seen.path,plain.path) && seen.contacts == plain.contacts && seen.first_contact == plain.first_contact &&
                      seen.closest_gap == plain.closest_gap && seen.closest_seconds == plain.closest_seconds &&
                      vehicle_pose_json(seen.end) == vehicle_pose_json(plain.end),"Measurements differ from a plain simulation");
            }
    const auto pair = pair_drives(runs.cases[0].series[0],runs.cases[0].series[1]);
    double peak = 0;
    for (std::size_t i=1;i<a.path.size();++i) peak = std::max(peak,std::hypot(a.path[i].x-b.path[i].x,a.path[i].z-b.path[i].z));
    check(pair && pair->steps == 48 && pair->differs_at == 0. && pair->gap.peak == peak && peak > .1,"Paired drives");
    check(comparison_holds(runs) && compare_repeats(runs.cases[0].series[0].runs)->same,"Repeats that agree");

    auto edited = made.record;
    edited["schedule"]["delay"] = 1;
    check(!comparison_holds(made.read(edited)),"A change to the delay must not pass with the original commands");
    edited = made.record;
    edited["check"]["selected"][0]["image"]["quality"] = .7;
    check(!comparison_holds(made.read(edited)),"A tape must use the camera of its checked start");

    // Light changes no picture of the standard camera, so both starts share one tile.
    const auto document = comparison_document(runs);
    check(document.at("equalDrives") == Json::parse(R"([["room,light=day","room,light=dusk"]])") && document == comparison_document(made.read()) &&
          document.at("cases").at(0).at("drives").at("straight").at(0).at("contacts") == a.contacts.size(),"Report: "+document.dump());
    check(document.at("contactWithBaseline") == Json::parse(R"({"around":{"both":0,"neither":0,"notComparable":0,"onlyBaseline":2,"onlyThis":0}})"),
          "Paired contacts: "+document.at("contactWithBaseline").dump());
    const auto overview = comparison_overview(runs);
    check(overview.sections.size() == 1 && overview.sections[0].tiles.size() == 1 && overview.sections[0].tiles[0].caption == "all cases","Equal drives once");
    std::string text;
    for (const auto& line : comparison_text(runs,"here")) text += line+"\n";
    for (const char* part : {"8 drives, none failed. All repeats are identical","1 case of the check could not be used",
                             "straight  contact in 2 of 2 drives\n","around    contact in 0 of 2 drives. Contact only with straight from 2, only with around from 0",
                             "straight  contact in every case, first at",
                             "around    no contact. Drove","contact with straight but not with around in every case","here/tapes/room,light=day/around-1.json",
                             "do not say whether a route was completed"})
        check(text.find(part) != std::string::npos,"Expected \""+std::string(part)+"\" in\n"+text);
}

// Drives that end alike but take another way are not equal.
void similar_drives(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,1,{"straight"});
    auto nearer = room();
    nearer["map"]["obstacles"][0]["z"] = 1;
    made.start("room,crate=far","room",{{"crate","far"}},room());
    made.start("room,crate=near","room",{{"crate","near"}},nearer);
    made.drive("room,crate=far","straight",1,ahead);
    made.drive("room,crate=near","straight",1,ahead);
    const auto runs = made.read();
    const auto tiles = comparison_overview(runs).sections.at(0).tiles;
    check(runs.cases[0].series[0].runs[0].measured->first_contact && runs.cases[1].series[0].runs[0].measured->first_contact &&
          comparison_document(runs).at("equalDrives").empty() && tiles.size() == 2 && tiles[1].caption == "crate=near","Two different contacts");
}

// Identical paths do not imply identical floor plans. A layout factor can
// move an obstacle without changing either driver's route.
void distinct_plans(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,1,{"straight"});
    for (const auto& [side,x] : {std::pair{"left",-1.4},std::pair{"right",1.4}}) {
        auto scene = room();
        scene["map"]["obstacles"][0]["x"] = x;
        const auto id = std::string("room,crate=")+side;
        made.start(id,"room",{{"crate",side}},scene);
        made.drive(id,"straight",1,ahead);
    }
    const auto runs = made.read();
    const auto& a = runs.cases[0].series[0].runs[0].measured;
    const auto& b = runs.cases[1].series[0].runs[0].measured;
    check(a && b && same_path(a->path,b->path) &&
          comparison_overview(runs).sections.at(0).tiles.size() == 2,"Distinct layouts need separate plans");
}

// Something goes wrong for one drive and nothing else.
void spoiled_evidence(const Assets& assets, const Camera& renderer) {
    auto spoil = [&](const std::string& reason, const std::function<void(Comparison&,const fs::path&)>& change) {
        Comparison made(assets,renderer,1,{"straight","around"});
        add_drives(made,1);
        change(made,made.directory.path/"tapes/room,light=dusk");
        const auto runs = made.read();
        const auto& bad = runs.cases[1].series[1].runs.at(0);
        check(!bad.measured && bad.problem.find(reason) != std::string::npos,"Expected \""+reason+"\", got \""+bad.problem+"\"");
        check(runs.cases[0].series[0].runs[0].measured && runs.cases[0].series[1].runs[0].measured && runs.cases[1].series[0].runs[0].measured,"One bad tape spoiled others");
        check(!comparison_holds(runs) && !pair_drives(runs.cases[1].series[0],runs.cases[1].series[1]),"A bad tape must not count");
        const auto entry = comparison_document(runs).at("cases").at(1);
        check(entry.at("drives").at("around").at(0).at("evidence") == "invalid" && entry.at("pairedWithBaseline").at("around").is_null() &&
              !entry.at("drives").at("around").at(0).contains("pathLength"),"Invalid evidence has no measurements");
    };
    auto edit = [](const fs::path& file, const std::function<void(Json&)>& change) {
        auto tape = read_json(file);
        change(tape);
        write_recording_file(file,tape.dump());
    };
    spoil("missing or linked",[](auto&, const fs::path& at) { fs::remove(at/"around-1.json"); });
    spoil("missing or linked",[](auto&, const fs::path& at) {
        fs::rename(at/"around-1.json",at/"elsewhere");
        fs::create_symlink(at/"elsewhere",at/"around-1.json");
    });
    spoil("belongs to another drive",[](auto&, const fs::path& at) { fs::copy_file(at/"straight-1.json",at/"around-1.json",fs::copy_options::overwrite_existing); });
    spoil("replay exactly",[&](auto&, const fs::path& at) { edit(at/"around-1.json",[](Json& tape) { tape["runs"][0][2] = .4; }); });
    spoil("replay exactly",[&](auto&, const fs::path& at) { edit(at/"around-1.json",[](Json& tape) { tape["evaluator"]["pathLength"] = 9; }); });
    spoil("lockstep capture",[&](auto&, const fs::path& at) { edit(at/"around-1.json",[](Json& tape) { tape["lockstep"]["frames"].erase(3); }); });
    spoil("recorded schedule",[](Comparison& made, const fs::path&) { made.record["runs"][3]["decisions"] = 11; });
    spoil("another image",[](Comparison& made, const fs::path&) { made.record["runs"][3]["firstImageSha256"] = marker("other"); });
    spoil("Invalid digest",[](Comparison& made, const fs::path&) { made.record["runs"][3]["digest"] = nullptr; });
    spoil("Unexpected tape name",[](Comparison& made, const fs::path&) { made.record["runs"][3]["tape"] = "tapes/../runs.json"; });
    spoil("There is no tape",[](Comparison& made, const fs::path&) { made.record["runs"][3]["tape"] = nullptr; });
    spoil("another map or camera",[&](Comparison& made, const fs::path& at) {
        // A valid drive of another room under the name of this one.
        Comparison other(assets,renderer,1,{"around"});
        other.start("x","x",{},room(41));
        other.drive("x","around",1,around);
        fs::copy_file(other.directory.path/"tapes/x/around-1.json",at/"around-1.json",fs::copy_options::overwrite_existing);
        made.record["runs"][3]["trace32"] = other.record["runs"][0]["trace32"];
    });
}

void failures_and_repeats(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,2,{"straight","around"});
    made.start("room","room",{},room());
    made.drive("room","straight",1,ahead);
    made.drive("room","around",1,around);
    made.drive("room","straight",2,[](std::size_t i) { return i < 7 ? 0 : .1; });
    made.drive("room","around",2,around,5);
    auto runs = made.read();
    const auto different = compare_repeats(runs.cases[0].series[0].runs), failed = compare_repeats(runs.cases[0].series[1].runs);
    check(!different->same && different->differs_at == 7*4/50. && !different->same_commands,"The second drive changed at decision 7");
    check(!failed->same && failed->differs_at == 5*4/50. && runs.cases[0].series[1].runs[1].measured->tape.size() == 20,"A partial drive keeps its evidence");
    std::string text;
    for (const auto& line : comparison_text(runs,"here")) text += line+"\n";
    for (const char* part : {"4 drives, 1 failed. Repeats differ for 2 of 2","NOT REPEATABLE at 0.56 s: the commands differ","FAILED at 0.40 s: ValueError: no idea"})
        check(text.find(part) != std::string::npos,"Expected \""+std::string(part)+"\" in\n"+text);
    const auto repeats = comparison_document(runs).at("cases").at(0).at("repeats");
    check(!comparison_holds(runs) && repeats.at("straight") == Json({{"result","different"},{"firstDifferenceSeconds",.56},{"cause","policy"}}),"Repeats: "+repeats.dump());

    const auto summary = comparison_document(runs);
    check(summary.at("cases")[0].at("pairedWithBaseline").at("around").is_null() &&
          summary.at("contactWithBaseline").at("around").at("notComparable") == 1 &&
          summary.at("outcomes").at("straight").at("notRepeatable") == 1 &&
          summary.at("outcomes").at("around").at("failed") == 1 &&
          !comparison_overview(runs).sections[0].tiles[0].picture,"A first success hid a failed or divergent repeat");

    // The same commands but another digest point at the images instead.
    auto record = made.record;
    record["runs"][2] = record["runs"][0];
    record["runs"][2]["repeat"] = 2;
    record["runs"][2]["tape"] = "tapes/room/straight-2.json";
    record["runs"][2]["digest"] = marker("other");
    fs::copy_file(made.directory.path/"tapes/room/straight-1.json",made.directory.path/"tapes/room/straight-2.json",fs::copy_options::overwrite_existing);
    runs = made.read(record);
    const auto images = compare_repeats(runs.cases[0].series[0].runs);
    check(!images->same && images->same_commands && !images->differs_at,"Other images for the same commands");

    // A policy that does not repeat spoils the comparison, even if nothing failed.
    Comparison unsteady(assets,renderer,2,{"straight"});
    unsteady.start("room","room",{},room());
    unsteady.drive("room","straight",1,ahead);
    unsteady.drive("room","straight",2,around);
    check(!comparison_holds(unsteady.read()),"Repeats that differ must not pass");

    // A policy that failed has no contact to compare, which is not the same as none.
    Comparison lost(assets,renderer,1,{"straight","around"});
    lost.start("room","room",{},room());
    lost.drive("room","straight",1,ahead);
    lost.drive("room","around",1,around,0);
    runs = lost.read();
    const auto document = comparison_document(runs);
    check(runs.cases[0].series[1].runs[0].measured->path.size() == 1 && document.at("outcomes").at("around").at("noContact") == 0 &&
          document.at("outcomes").at("around").at("failed") == 1 && document.at("contactWithBaseline").at("around").at("notComparable") == 1 &&
          comparison_text(runs,"here")[3] == "  around    no eligible drives, 1 failed","Failed at the first decision: "+document.dump());

    // What did not run is missing, and never counts as a result.
    record = made.record;
    record["complete"] = false;
    record["runs"].erase(1);
    record["runs"].erase(1);
    record["runs"].erase(1);
    runs = made.read(record);
    const auto lines = comparison_text(runs,"here");
    check(!runs.cases[0].series[0].result() && !runs.cases[0].series[1].result(),"Incomplete repeat sets must not count");
    check(lines[0].rfind("PARTIAL: 1 of 4 drives",0) == 0 && !comparison_holds(runs) && !compare_repeats(runs.cases[0].series[0].runs) &&
          comparison_document(runs).at("complete") == false && comparison_document(runs).at("drives").at("kept") == 1,"Partial comparison: "+lines[0]);
}

void rejected_records(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,1,{"straight"});
    made.start("room,light=-10","room",{{"light","-10"}},room());
    made.drive("room,light=-10","straight",1,ahead);
    made.read();
    auto reject = [&](const std::string& reason, const std::function<void(Json&)>& change) {
        auto record = made.record;
        change(record);
        rejects(reason,[&] { made.read(record); });
    };
    reject("version 1 record",[](Json& r) { r["kind"] = "check"; });
    reject("Unknown field",[](Json& r) { r["extra"] = 1; });
    reject("Incomplete",[](Json& r) { r["check"].erase("unusable"); });
    reject("Incomplete",[](Json& r) { r["runs"][0]["policy"] = "stranger"; });
    reject("Incomplete",[](Json& r) { r["runs"][0].erase("repeat"); });
    reject("out of order",[](Json& r) { r["runs"].push_back(r["runs"][0]); r["schedule"]["repeats"] = 2; });
    reject("repeat",[](Json& r) { r["runs"][0]["repeat"] = 2; });
    reject("Duplicate case",[](Json& r) { r["check"]["selected"].push_back(r["check"]["selected"][0]); });
    reject("Too many or too few",[](Json& r) { for (int i=0;i<5;++i) r["policies"].push_back({{"name","p"+std::to_string(i)}}); });
    reject("completion flag",[](Json& r) { r["complete"] = false; });
    reject("Invalid schedule",[](Json& r) { r["schedule"]["steps"] = 601; });
    reject("Invalid schedule",[](Json& r) { r["schedule"]["decisions"] = Tape::max_steps; });
    reject("conditions disagree",[](Json& r) { r["check"]["selected"][0]["levels"]["light"] = "day"; });
    reject("Duplicate policy",[](Json& r) { r["policies"].push_back({{"name","Straight"}}); });
    reject("Unknown status",[](Json& r) { r["runs"][0]["status"] = "won"; });
    for (const char* name : {"../room","a/b","","\x1b[2J","-room"}) reject("Invalid name",[&](Json& r) { r["check"]["selected"][0]["id"] = name; });
    reject("Invalid name",[](Json& r) { r["check"]["selected"][0]["levels"]["light"] = "a\nb"; });
    write_recording_file(made.directory.path/"runs.json",std::string("{\"a\":1,\"a\":2}"));
    rejects("Duplicate",[&] { read_policy_runs(made.directory.path,assets); });
    fs::remove(made.directory.path/"runs.json");
    rejects("no runs.json",[&] { read_policy_runs(made.directory.path,assets); });
}

// The plan shows the way that a slow car took, with steps far below a pixel,
// and not a line from its start to its end.
void pictures(const Assets& assets) {
    const World start(room(),assets);
    const Tone tone{92,170,255};
    const ImageSize size{240,180};
    std::vector<Vec> arc;
    for (int i=0;i<=900;++i) arc.push_back({-1.4*std::cos(i*pi/1800),2.6-1.4*std::sin(i*pi/1800)});
    // Far fewer points, none of them off the arc, and no gap much wider than asked.
    const auto thin = thin_path(arc,.05);
    double widest = 0;
    for (std::size_t i=1;i<thin.size();++i) widest = std::max(widest,std::hypot(thin[i].x-thin[i-1].x,thin[i].z-thin[i-1].z));
    check(thin.size() > 35 && thin.size() < 50 && widest < .054 && thin.front().x == arc.front().x && thin.back().z == arc.back().z &&
          thin_path(std::vector<Vec>{},.05).empty(),"Thinned path of "+std::to_string(thin.size())+" points");
    const auto view = plan_view({&arc},.47,size);
    const PlanDrive parked{{245,150,66},{start.pose.position},{},start.pose}, slow{tone,arc,{700},{arc.back(),{1,0}}};
    const auto image = draw_floor_plan(start,{parked,slow},view,size);
    check(image.size.width == 240 && image.rgb.size() == 240*180*3,"Size of a plan");
    auto at = [&](Vec p) {
        const int x = int(120+(p.x-view.center.x)*240/view.width), y = int(90+(p.z-view.center.z)*240/view.width);
        const auto* pixel = &image.rgb[3*(y*240+x)];
        return Tone{pixel[0],pixel[1],pixel[2]};
    };
    auto near = [](Tone a, Tone b) { return std::abs(a.r-b.r)+std::abs(a.g-b.g)+std::abs(a.b-b.b) < 60; };
    for (std::size_t i : {100,250,450,600}) check(near(at(arc[i]),tone),"The path is missing at step "+std::to_string(i));
    check(!near(at({(arc.front().x+arc.back().x)/2,(arc.front().z+arc.back().z)/2}),tone),"The plan shows a shortcut");
    check(near(at(arc[700]),tones::coral) && near(at({.3,.85}),{122,122,122}),"Contact and crate");
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 3) throw std::invalid_argument("Expected a map and the asset directory");
        const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        const Camera renderer = make_renderer("software");
        measures(assets,renderer);
        similar_drives(assets,renderer);
        distinct_plans(assets,renderer);
        spoiled_evidence(assets,renderer);
        failures_and_repeats(assets,renderer);
        rejected_records(assets,renderer);
        pictures(assets);
        std::cout << "Measured drives, spoiled evidence, repeats, records and plans agree\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
