// Plans and their cases, and what a check reports about one scenario.
#include "lab/check.hpp"
#include "lab/check_report.hpp"
#include "lab/images.hpp"
#include "scene/asset_loader.hpp"
#include "sensor/jpeg.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <set>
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
    throw std::runtime_error("Accepted a plan with this problem: "+reason);
}

std::vector<std::string> ids(const std::vector<PlanCase>& cases) {
    std::vector<std::string> names;
    for (const auto& entry : cases) names.push_back(entry.id);
    return names;
}

constexpr auto two_factors = R"({
    "version": 1,
    "maps": {"room": "rooms/a.json", "hall": "/maps/b.json"},
    "common": {"patch": {"fps": 50}, "image": {"width": 160}},
    "factors": {
        "mount": {"up": {"patch": {"camera": {"pitchDownRadians": -0.1}}}, "down": {"patch": {"camera": {"pitchDownRadians": 0.2}}}},
        "light": {"supplied": {}, "dim": {"patch": {"map": {"light": {"lux": 20}}}, "image": {"rendering": "picar"}}}
    }})";

void plans() {
    const auto plan = read_plan(two_factors,"plans");
    check(plan.maps[0].file == fs::path("plans/rooms/a.json") && plan.maps[1].file == fs::path("/maps/b.json"),"Map paths");
    // Nested in the order of the file, but named in an order that survives editing it.
    const auto cases = plan_cases(plan,Design::combinations,8);
    check(ids(cases) == std::vector<std::string>{
        "room,light=supplied,mount=up","room,light=dim,mount=up","room,light=supplied,mount=down","room,light=dim,mount=down",
        "hall,light=supplied,mount=up","hall,light=dim,mount=up","hall,light=supplied,mount=down","hall,light=dim,mount=down"},"Case order");
    const Json patch = {{"fps",50},{"camera",{{"pitchDownRadians",.2}}},{"map",{{"light",{{"lux",20}}}}}};
    check(cases[3].patch == patch && cases[3].map == 0 && cases[7].patch == patch && cases[7].map == 1,"Combined patch");
    check(cases[3].image.width == 160 && cases[3].image.height == 240 && cases[3].image.rendering == Rendering::picar &&
          cases[2].image.rendering == Rendering::standard,"Combined camera options");

    // A level without changes is the map as supplied, which is there once.
    check(ids(plan_cases(plan,Design::one_at_a_time,8)) == std::vector<std::string>{
        "room","room,mount=up","room,mount=down","room,light=dim","hall","hall,mount=up","hall,mount=down","hall,light=dim"},"One at a time");
    const auto one = plan_cases(plan,{"hall,mount=down,light=dim","room","room,light=dim"});
    check(ids(one) == std::vector<std::string>{"hall,light=dim,mount=down","room","room,light=dim"} &&
          one[0].patch == cases[7].patch && one[1].patch == Json{{"fps",50}},"Cases by name");
    for (const char* name : {"room,light=off","room,light","room,","room,light=dim,light=dim","roo","rooms","attic",""})
        rejects("Unknown case",[&] { plan_cases(plan,{name}); });
    rejects("Two cases are called room",[&] { plan_cases(plan,{"room","room"}); });
    rejects("more than 7 cases",[&] { plan_cases(plan,Design::combinations,7); });
    rejects("more than 7 cases",[&] { plan_cases(plan,Design::one_at_a_time,7); });

    // A saved map is named after its case. It must not pass for another one.
    auto saved = plan;
    saved.maps = {{"room","a.json"},{"room,light=dim","b.json"}};
    saved.factors.erase(saved.factors.begin());
    rejects("Two cases are called room,light=dim",[&] { plan_cases(saved,{"room,light=dim"}); });
    rejects("Two cases",[&] { plan_cases(saved,Design::one_at_a_time,100); });
    saved.factors.clear();
    check(ids(plan_cases(saved,Design::combinations,2)) == std::vector<std::string>{"room","room,light=dim"},"Saved map names");
}

void rejected_plans() {
    auto plan = [](const std::string& factors, const std::string& maps = R"({"room": "a.json"})") {
        plan_cases(read_plan("{\"version\":1,\"maps\":"+maps+",\"factors\":"+factors+"}",""),Design::combinations,100);
    };
    auto level = [](const char* patch) { return "{\"on\":{\"patch\":"+std::string(patch)+"}}"; };
    auto both = [&](const char* a, const char* b) { plan("{\"one\":"+level(a)+",\"two\":"+level(b)+"}"); };
    both(R"({"map":{"light":{"lux":9}}})",R"({"map":{"light":{"ambient":1}},"fps":20})");
    both(R"({"map":{"light":{"lux":9}}})",R"({"map":{"light":{}}})");
    rejects("one=on and two=on both set map.light.lux",[&] { both(R"({"map":{"light":{"lux":9}}})",R"({"map":{"light":{"lux":9}}})"); });
    rejects("both set map.light",[&] { both(R"({"map":{"light":{"lux":9}}})",R"({"map":{"light":5}})"); });
    rejects("both set map.obstacles",[&] { both(R"({"map":{"obstacles":[]}})",R"({"map":{"obstacles":[{"id":"a"}]}})"); });
    rejects("both set image.width",[&] { plan(R"({"a":{"s":{"image":{"width":80}}},"b":{"s":{"image":{"width":80}}}})"); });
    rejects("null",[&] { plan("{\"one\":"+level(R"({"map":{"light":null}})")+"}"); });
    rejects("Unknown field: lux",[&] { plan(R"({"light":{"dim":{"lux":3}}})"); });
    rejects("Unknown field: device",[&] { plan(R"({"camera":{"pi":{"image":{"device":"pi4"}}}})"); });
    rejects("Expected standard, picar",[&] { plan(R"({"camera":{"pi":{"image":{"rendering":"pi"}}}})"); });
    rejects("width",[&] { plan(R"({"camera":{"big":{"image":{"width":4000}}}})"); });
    rejects("integer for image.width",[&] { plan(R"({"size":{"small":{"image":{"width":80.5}}}})"); });
    rejects("file name for map room",[&] { plan("{}",R"({"room":"a.json\u0000ignored"})"); });
    rejects("Factor light has no levels",[&] { plan(R"({"light":{}})"); });
    rejects("two entries called dim in light",[&] { plan(R"({"light":{"dim":{},"dim":{}}})"); });
    rejects("two entries called light in factors",[&] { plan(R"({"light":{"dim":{}},"light":{"off":{}}})"); });
    rejects("Duplicate",[&] { plan(R"({"light":{"dim":{"patch":{"fps":5,"fps":6}}}})"); });
    for (const char* name : {"a b","a/b","a,b","a=b","","\u00e9"})
        rejects("can have only",[&] { plan("{\""+std::string(name)+"\":{\"on\":{}}}"); });
    for (const char* name : {"../a","-a",".a","a b","a:b"})
        rejects("can have only",[&] { plan("{}","{\""+std::string(name)+"\":\"a.json\"}"); });
    // Some file systems ignore case.
    rejects("Two levels of light are called DIM",[&] { plan(R"({"light":{"dim":{},"DIM":{}}})"); });
    rejects("Two maps are called Room",[&] { plan("{}",R"({"room":"a.json","Room":"b.json"})"); });
    rejects("a and b are the same map file",[&] { plan("{}",R"({"a":"x.json","b":"./x.json"})"); });
    rejects("at least one map",[&] { plan("{}","{}"); });
    rejects("Expected maps to be an object",[&] { plan("{}",R"(["a.json"])"); });
    rejects("file name for map a",[&] { plan("{}",R"({"a":{"file":"a.json"}})"); });
    rejects("shorter names",[&] { plan("{\""+std::string(150,'f')+"\":{\""+std::string(50,'l')+"\":{}}}"); });
    for (const char* text : {"","[]","{}",R"({"version":2})",R"({"version":1,"map":{}})"})
        rejects("",[&] { read_plan(text,""); });
    std::string levels;
    for (int l=0;l<60000;++l) levels += (l ? ",\"" : "\"")+std::to_string(l)+"\":{}";
    rejects("too large",[&] { plan("{\"seed\":{"+levels+"}}"); });

    // The product of 40 factors with ten levels would overflow any integer.
    Plan huge;
    huge.maps = {{"room","a.json"}};
    for (int f=0;f<40;++f) {
        Plan::Factor factor{"f"+std::to_string(f),{}};
        for (int l=0;l<10;++l) factor.levels.push_back({std::to_string(l),{{"patch",{{"x"+std::to_string(f),l}}}}});
        huge.factors.push_back(factor);
    }
    rejects("more than 2000 cases",[&] { plan_cases(huge,Design::combinations,2000); });
    check(plan_cases(huge,Design::one_at_a_time,401).size() == 401,"Many factors, one at a time");
    for (int l=10;l<800;++l) huge.factors[0].levels.push_back({std::to_string(l),{{"patch",{{"x0",l}}}}});
    rejects("at most 1000 levels",[&] { plan_cases(huge,{"room"}); });
}

// Read a description back and list the cases that it names.
std::set<std::size_t> named_cases(const std::vector<Levels>& all, const std::vector<std::string>& described) {
    std::set<std::size_t> result;
    for (const auto& text : described)
        for (std::size_t i=0;i<all.size();++i) {
            bool fits = true;
            for (std::size_t at=0;at<text.size();) {
                const auto end = std::min(text.find(", ",at),text.size()), equals = text.find('=',at);
                const auto levels = "/"+text.substr(equals+1,end-equals-1)+"/";
                fits &= levels.find("/"+all[i].at(text.substr(at,equals-at))+"/") != std::string::npos;
                at = end+2;
            }
            if (fits) result.insert(i);
        }
    return result;
}

void descriptions() {
    std::vector<Levels> all;
    for (const char* camera : {"standard","picar"})
        for (const char* lag : {"none","long"})
            for (const char* light : {"day","dim","dark"}) all.push_back({{"camera",camera},{"lag",lag},{"light",light}});
    const CaseLevels cases(all);
    using Text = std::vector<std::string>;
    check(cases.describe({7,10},4) == Text{"camera=picar, light=dim"},"A combination of levels");
    check(cases.describe({7,8,10,11},4) == Text{"camera=picar, light=dim/dark"},"Several levels of one factor");
    check(cases.describe({2,5,7,8,10,11},4) == Text{"light=dark","camera=picar, light=dim/dark"},"Two combinations");
    check(cases.describe({0,1,2,3,4,5,6,7,8,9,10,11},4) == Text{""},"All cases");
    check(cases.describe({0,4,8,9},2).empty(),"Too many combinations to list");
    const CaseLevels alone({{},{{"lag","long"}},{{"light","dim"}},{{"light","dark"}},{{"light","off"}}});
    check(alone.describe({3},4) == Text{"light=dark"} && alone.describe({0},4) == Text{"as supplied"} &&
          alone.describe({0,1,2,4},4) == Text({"as supplied","lag=long","light=dim/off"}) &&
          alone.describe({0,1,2,4},2).empty() &&
          alone.describe({1,2,3,4},4) == Text({"lag=long","any light"}) && alone.describe({0,1,2,3,4},1) == Text{""},"One factor at a time");
    const CaseLevels chosen({{{"lag","long"},{"light","dim"}},{{"light","dim"}},{}});
    check(chosen.describe({1},4) == Text{"lag=(as supplied), light=dim"} && chosen.describe({0,1},4) == Text{"light=dim"},"Chosen cases");

    std::mt19937 random(7);
    for (int round=0;round<400;++round) {
        std::vector<std::size_t> picked;
        for (std::size_t i=0;i<all.size();++i) if (random()%3 == 0) picked.push_back(i);
        check(named_cases(all,cases.describe(picked,all.size())) == std::set<std::size_t>(picked.begin(),picked.end()),
              "A description names other cases");
    }
}

// Two maps in three lights. One light is too dark and one map has a problem of
// its own in every case.
void grouping() {
    const auto plan = read_plan(R"({"version":1,"maps":{"a":"x/a.json","b":"x/b.json"},
        "factors":{"lag":{"none":{},"long":{"patch":{"fidelity":{"startupLagMs":9}}}},
                   "light":{"day":{},"dusk":{"patch":{"map":{"light":{"lux":50}}}},"night":{"patch":{"map":{"light":{"lux":1}}}}}}})","");
    std::vector<CheckResult> results;
    for (const auto& entry : plan_cases(plan,Design::combinations,12)) {
        const bool night = entry.levels.at("light") == "night";
        Json problems = Json::array();
        if (night) problems.push_back({{"severity","warning"},{"code","dark"},{"message","Too dark"}});
        if (entry.map == 1) problems.push_back({{"severity","error"},{"code","spawn"},{"message","No room"}});
        const char* status = entry.map == 1 ? "error" : night ? "warning" : "ok";
        results.push_back({entry,{{"id",entry.id},{"status",status},{"problems",problems}},
                           entry.map == 1 ? std::vector<unsigned char>{} : std::vector<unsigned char>(1,night ? 9 : 200)});
    }
    const auto maps = group_by_map(plan,results);
    check(maps.size() == 2 && maps[0].name == "a" && maps[0].summary() == "4 ok, 2 with warnings" &&
          maps[1].summary() == "6 with errors","Groups by map");
    const auto notes = maps[1].notes();
    check(maps[0].notes()[0].text == "light=night: Too dark" && notes.size() == 2 && notes[0].failed && !notes[1].failed &&
          notes[0].text == "all cases: No room" && notes[1].text == "light=night: Too dark","Errors first, with conditions");
    const auto sections = check_overview(plan,maps).sections;
    const auto& tiles = sections.at(0).tiles;
    check(sections.size() == 2 && tiles.size() == 2 && tiles[0].caption == "light=day/dusk" && tiles[0].mark.empty() &&
          tiles[1].caption == "light=night" && tiles[1].mark == "dark" && sections[1].tiles.empty(),"Different pictures once");
    const auto document = check_document(plan,"combinations",results);
    check(document.at("maps").at("a") == Json({{"cases",6},{"ok",4},{"warning",2},{"error",0}}) &&
          document.at("plan").at("maps").at("a") == "a.json" && document.at("cases").size() == 12 &&
          document.at("identicalFirstImages") == Json::parse(R"([["a,lag=none,light=day","a,lag=none,light=dusk","a,lag=long,light=day",
              "a,lag=long,light=dusk"],["a,lag=none,light=night","a,lag=long,light=night"]])"),"Report: "+document.dump());
    // The plan in a report can be checked again.
    check(ids(plan_cases(read_plan(document.at("plan").dump(),"x"),Design::combinations,12)).size() == 12,"Plan from a report");

    std::vector<CheckResult> many;
    for (std::size_t i=0;i<20;++i)
        many.push_back({results[i%6].entry,{{"status","error"},{"problems",{{{"severity","error"},{"code","map"},{"message",std::to_string(i)}}}}}});
    const auto capped = group_by_map(plan,many)[0].notes();
    check(capped.size() == 13 && capped.back().text == "and 8 other kinds of problems in some cases","A long list of problems");
}

Json room(const std::string& obstacles = "[]") {
    auto scene = Json::parse(R"({
        "scenarioId": "check-room", "fps": 50, "map": {"columns": 6, "rows": 7},
        "spawn": {"x": 0, "z": 1, "headingRadians": -1.5707963267948966},
        "vehicle": {"speedUnitsPerFrame": 0.03, "wheelbase": 0.46, "radius": 0.26, "maxSteeringAngleRadians": 0.6},
        "camera": {"height": 0.17, "pitchDownRadians": 0.1, "verticalFovDegrees": 65, "near": 0.03, "far": 12,
                   "barrelDistortion": 0, "vignette": 0},
        "materials": {"floor": [120, 110, 96], "obstacle": [40, 80, 150], "wall": [226, 222, 210], "seed": 2, "textureScale": 1}})");
    scene["map"]["obstacles"] = Json::parse(obstacles);
    return scene;
}

constexpr auto crate = R"([{"id":"crate","x":0.9,"z":-1.2,"width":0.8,"depth":0.6,"height":0.7,"rotationRadians":0.3,"boundary":false}])";
constexpr auto front = R"({"id":"front","x":0,"z":0.6,"width":2,"depth":0.2,"height":1,"rotationRadians":0,"boundary":false})";
constexpr auto back = R"({"id":"back","x":0,"z":1.4,"width":2,"depth":0.2,"height":1,"rotationRadians":0,"boundary":false})";

std::string codes(const Json& report) {
    std::string text = report.at("status");
    for (const auto& problem : report.at("problems"))
        text += " "+problem.at("severity").get<std::string>()+":"+problem.at("code").get<std::string>();
    return text;
}

void starts(const Assets& assets, const Camera& renderer) {
    const ImageRequest image{160,120,.8};
    auto look = [&](const Json& scene, const Json& patch = Json::object()) { return check_case(scene,patch,image,assets,renderer); };
    auto expect = [&](const Json& scene, const Json& patch, const std::string& outcome, const std::string& message = "") {
        const auto checked = look(scene,patch);
        check(codes(checked.report) == outcome,"Expected "+outcome+" for "+patch.dump()+", got "+checked.report.dump());
        std::string text;
        for (const auto& problem : checked.report.at("problems")) text += problem.at("message").get<std::string>()+"\n";
        check(text.find(message) != std::string::npos,"Expected \""+message+"\" in "+text);
        check(checked.image.empty() == (checked.report.at("status") == "error"),"An image belongs to every usable case");
        return checked.report;
    };

    // The report repeats exactly and its first image is what a driver gets.
    const auto scene = room(crate);
    const auto clear = look(scene);
    check(codes(clear.report) == "ok" && clear.scene == scene && clear.report.at("starts") == Json({{"spawn","fits"},{"tour","none"}}),
          "A clear start: "+clear.report.dump());
    const auto repeat = look(scene);
    check(repeat.report == clear.report && repeat.image == clear.image,"The same case gave another report");
    LockstepOptions options;
    options.image = image;
    options.decoded = false;
    Lockstep drive(scene,assets,renderer,options);
    check(*drive.respond(R"({"type":"observe"})").image == clear.image,"The first image differs from a lockstep drive");
    const auto& probe = clear.report.at("probe").at("forward");
    const auto& last = clear.report.at("exposures").at(1);
    check(clear.report.at("firstImageRepeats") == true && clear.report.at("stepSeconds") == .02 && probe.at("steps") == 16 &&
          last.at("frameIndex") == 16 && last.at("simulationTimeMs") == 320 && probe.at("firstMotionSeconds") == .02 &&
          clear.report.at("exposures").at(0).at("frameIndex") == 0 &&
          last.at("jpegFnv32") != clear.report.at("exposures").at(0).at("jpegFnv32"),"Exposures and their times");

    // Obstacles, with their names, at the spawn and close to it.
    const auto blocks = std::string("[")+front+","+back+"]";
    expect(room(std::string("[")+front+"]"),Json::object(),"warning warning:forward warning:flat","blocked by front after 0.065 units. Reverse is clear");
    expect(room(std::string("[")+front+"]"),{{"fidelity",{{"driveModel","rc"},{"rc",{{"reverseRatio",.05}}}}}},
           "warning warning:forward warning:flat","Reverse covers only");
    // Cars often start with their back to a wall.
    auto report = expect(room(std::string("[")+back+"]"),Json::object(),"ok");
    check(report.at("probe").at("reverse").at("blockedBy") == "back","Blocked reverse");
    report = expect(room(blocks),Json::object(),"warning warning:boxed-in warning:flat","Reverse is blocked by back after 0.065");
    check(report.at("probe").at("forward").at("blockedBy") == "front" && report.at("probe").at("forward").at("clear") == false,"Probe fields");
    report = expect(room(blocks),{{"spawn",{{"z",.8}}}},"error error:spawn","In the way: front");
    check(report.at("starts") == Json{{"spawn","blocked"}},"Blocked spawn");
    expect(scene,{{"spawn",{{"z",-3.4}}}},"error error:spawn","the edge of the map");
    expect(scene,{{"spawn",{{"z",-3.1}}}},"warning warning:forward warning:flat","Forward is blocked by the edge of the map after 0.165 units");

    // A loose prop gives way a little. The probe meets it where it is then.
    auto loose = scene;
    loose["map"]["instances"] = {{{"id","carton"},{"asset","printed-carton"},{"x",0},{"z",.4},{"rotationRadians",.1},
                                  {"motion",{{"massKg",.25},{"friction",.4}}}}};
    const auto pushed = expect(loose,{{"fidelity",{{"objectMotion",true}}}},"warning warning:forward","blocked by carton");
    const auto fixed = expect(loose,Json::object(),"warning warning:forward","blocked by carton");
    check(pushed.at("probe").at("forward").at("distance").get<double>() > fixed.at("probe").at("forward").at("distance").get<double>()+.01,
          "The probe ignores a prop that moved");

    // A delayed or slowly accelerating car is not an obstructed one.
    report = expect(scene,{{"fidelity",{{"startupLagMs",5000},{"driveModel","rc"}}}},"ok");
    check(report.at("probe").at("forward").at("firstMotionSeconds") > 5,"Motor lag");
    expect(scene,{{"vehicle",{{"speedUnitsPerFrame",0}}}},"warning warning:slow","covers only 0.0 units in 3.0 s without contact");

    // The budget covers motor lag and rounds up only for a partial tick.
    auto stopped = scene;
    stopped["fps"] = 60;
    stopped["vehicle"]["speedUnitsPerFrame"] = 0;
    for (const auto& [lag,ticks] : {std::pair{0,180}, {100,186}, {101,187}}) {
        auto run = look(stopped,{{"fidelity",{{"startupLagMs",lag}}}});
        check(run.report.at("probe").at("forward").at("steps") == ticks &&
              run.report.at("exposures").at(1).at("frameIndex") == ticks,"Probe time budget");
    }
    auto exact = look(scene,{{"vehicle",{{"speedUnitsPerFrame",.047}}}});
    check(exact.report.at("probe").at("forward").at("steps") == 10 &&
          exact.report.at("probe").at("reverse").at("steps") == 10,"Stop at exactly one length");

    // Tour and spawn are separate starts.
    auto touring = scene;
    touring["tour"] = {{"x",-1},{"z",0},{"headingRadians",0},{"steering",.3}};
    check(expect(touring,Json::object(),"ok").at("starts").at("tour") == "fits","Tour that fits");
    report = expect(touring,{{"tour",{{"x",.9},{"z",-1.2}}}},"warning warning:tour","In the way of the tour: crate");
    check(report.at("starts") == Json({{"spawn","fits"},{"tour","blocked"}}),"Blocked tour");
    expect(touring,{{"tour",{{"steering",7}}}},"warning warning:tour","steering");

    // Mistakes that load. The names of objects matter to patches and messages.
    auto twins = scene;
    twins["map"]["obstacles"].push_back(twins["map"]["obstacles"][0]);
    expect(twins,Json::object(),"warning warning:names","Two objects are called crate");
    expect(scene,{{"map",{{"obstacles",{{"crate",{{"x",9}}}}}}}},"warning warning:outside","crate lies outside the room");

    // Pictures that show nothing.
    const Json off = {{"map",{{"light",{{"ambient",0},{"directionals",{{{"direction",{{"x",0},{"y",1},{"z",0}}},{"intensity",0}}}}}}}}};
    expect(scene,varied_scene(off,{{"camera",{{"pitchDownRadians",.5}}}}),"warning warning:dark");
    expect(scene,{{"camera",{{"pitchDownRadians",-1.2}}}},"warning warning:flat");
    const Json glare = {{"map",{{"light",{{"ambient",4}}}}},{"camera",{{"pitchDownRadians",.9}}}};
    expect(scene,glare,"warning warning:bright");

    // Anything that the loader refuses, in its own words.
    expect(scene,{{"map",{{"instances",{{{"id","sofa"},{"asset","sofa-xl"},{"x",0},{"z",0},{"rotationRadians",0}}}}}}},"error error:map","Unknown asset: sofa-xl");
    expect(scene,{{"lux",3}},"error error:map","Unknown field: lux");
    expect(Json::array(),Json::object(),"error error:map","Expected a JSON object");
    const auto unreadable = unreadable_case("no such file");
    check(codes(unreadable.report) == "error error:map" && unreadable.scene.is_null() && unreadable.image.empty(),"Unreadable map");
}

void overviews() {
    // At this size the sheet must show the recorded pixels unchanged.
    const ImageSize size{240,180};
    std::vector<unsigned char> rgb;
    for (int i=0;i<size.width*size.height;++i) for (int c=0;c<3;++c) rgb.push_back(static_cast<unsigned char>((i%size.width)/2+40*c));
    const auto jpeg = encode_jpeg(rgb,size,.9);
    const auto expected = decode_jpeg(jpeg,size);
    std::vector<DecodedImage> pages;
    auto keep = [&](const DecodedImage& page) { pages.push_back(page); };
    const auto picture = [&] { return read_jpeg(jpeg); };
    const std::string name(100000,'w'); // a map can hold any name
    const OverviewNote error{tones::coral,"Error",name}, warning{tones::gold,"Warning",name};
    const OverviewSection mixed{"","",{},{{"one","",{},picture},{"two",name,{error}},{"three","",{warning},picture,"dark"}}};
    draw_overview({"Title","",{},{mixed,{"four",name,{error,warning}}}},keep);
    check(pages.size() == 1 && pages[0].size.height < 1200,"Long names fit on one page");
    const auto& page = pages[0];
    check(page.rgb.size() == std::size_t(page.size.width)*page.size.height*3,"Page size");
    bool shown = false;
    for (int top=0;!shown && top<page.size.height-size.height;++top) {
        shown = true;
        for (int y=0;shown && y<size.height;++y)
            shown = std::equal(expected.begin()+y*size.width*3,expected.begin()+(y+1)*size.width*3,
                               page.rgb.begin()+((top+y)*page.size.width+24)*3);
    }
    check(shown,"The sheet does not show the recorded image");
    pages.clear();
    OverviewSection many{"many",""};
    many.tiles.assign(100,{"","level=x",{},picture});
    draw_overview({"Title","",{},{many,{"failed","3 with errors",{{tones::coral,"Error","all cases: Unknown asset"}},{}}}},keep);
    check(pages.size() == 2,"Ten rows fit on the first page and seven on the next");
    for (const auto& sheet : pages) check(sheet.size.height <= 2400 && encode_jpeg(sheet.rgb,sheet.size,.9).size() > 1000,"Page height");

    // Long words above the pictures take more lines. They never run off the page.
    auto height = [&](const std::string& subtitle, const std::vector<OverviewNote>& legend) {
        pages.clear();
        draw_overview({"Title",subtitle,legend,{mixed}},keep);
        return pages.at(0).size.height;
    };
    std::string sentence;
    for (int i=0;i<30;++i) sentence += "several words ";
    const int plain = height("short",{});
    check(height(sentence,{}) >= plain+2*17 && height("short",{{tones::gold,"one","thing"},{tones::grey,"two","things"}}) == plain+2*17+8,"Header lines");
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 3) throw std::invalid_argument("Expected a map and the asset directory");
        plans();
        rejected_plans();
        descriptions();
        grouping();
        overviews();
        starts(std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2])),make_renderer("software"));
        std::cout << "Plans, case descriptions, starts and overview pages agree\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
