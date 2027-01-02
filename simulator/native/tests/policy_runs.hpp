// A comparison directory as tools/compare.py makes it, with commands chosen by
// a test instead of a policy.
#pragma once
#include "lab/comparison.hpp"
#include "lab/files.hpp"
#include "lab/lockstep.hpp"
#include "lab/sha256.hpp"
#include <algorithm>
#include <functional>
#include <map>

namespace policy_runs {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
using Assets = std::shared_ptr<const AssetCatalog>;
using Camera = std::shared_ptr<const Renderer>;

struct TempDir {
    fs::path path = fs::temp_directory_path()/("compare-test-"+new_epoch());
    TempDir() { fs::create_directory(path); }
    ~TempDir() { std::error_code ignored; fs::remove_all(path,ignored); }
};

// A crate stands in the way of a car that drives straight on.
inline Json room(double lux = 300) {
    return {{"scenarioId","compare-room"},{"fps",50},{"spawn",{{"x",0},{"z",2.4},{"headingRadians",-pi/2}}},
            {"map",{{"columns",6},{"rows",7},{"light",{{"lux",lux}}},
                    {"obstacles",{{{"id","crate"},{"x",.1},{"z",.9},{"width",.8},{"depth",.5},{"height",.6},{"rotationRadians",.2},{"boundary",false}}}}}},
            {"vehicle",{{"speedUnitsPerFrame",.04},{"wheelbase",.46},{"radius",.26},{"maxSteeringAngleRadians",.6}}},
            {"camera",{{"height",.18},{"pitchDownRadians",.1},{"verticalFovDegrees",64},{"near",.03},{"far",12},{"barrelDistortion",0},{"vignette",0}}},
            {"materials",{{"floor",{128,120,104}},{"obstacle",{70,110,150}},{"wall",{220,216,204}},{"seed",4u},{"textureScale",1}}}};
}

// Stands in for the digest of a whole drive. The pipe tests exercise real ones.
inline std::string marker(const std::string& text) {
    auto value = std::to_string(recording_checksum(text));
    return std::string(64-value.size(),'0')+value;
}

class Comparison {
public:
    static constexpr std::size_t decisions = 12, steps = 4;
    using Steering = std::function<double(std::size_t)>; // by the number of the decision
    TempDir directory;
    Json record;
    std::map<std::string,std::vector<std::vector<unsigned char>>> delivered{}; // every image, by tape

    Comparison(Assets assets, Camera renderer, std::size_t repeats, const std::vector<std::string>& policies,
               std::size_t delay = 0, ImageRequest image = {80,60,.8})
        : assets_(std::move(assets)), renderer_(std::move(renderer)), delay_(delay), image_(image) {
        record = {{"schemaVersion",1},{"kind","policy-runs"},{"classification","non-sensor"},{"complete",true},
                  {"schedule",{{"decisions",decisions},{"steps",steps},{"delay",delay},{"repeats",repeats}}},{"policies",Json::array()},
                  {"check",{{"reportSha256",marker("check")},{"cases",3},{"unusable",{{{"id","blocked"},{"problems",{"spawn"}}}}},{"selected",Json::array()}}},
                  {"runs",Json::array()}};
        for (const auto& name : policies) record["policies"].push_back({{"name",name},{"file",name+".py"},{"sha256",marker(name)}});
    }

    void start(const std::string& id, const std::string& map, const Levels& levels, const Json& scene) {
        scenes_[id] = scene;
        Json image = {{"width",image_.width},{"height",image_.height},{"quality",image_.quality},{"rendering",rendering_name(image_.rendering)}};
        if (image_.rendering == Rendering::picar) image["surfaceVersion"] = 2;
        record["check"]["selected"].push_back({{"id",id},{"map",map},{"levels",levels},{"warnings",Json::array()},{"firstJpegFnv32",1},{"image",image}});
        record["check"]["cases"] = std::max<std::size_t>(3,record["check"]["selected"].size()+1); // with the blocked one
    }

    // A failure ends the drive after the next image.
    void drive(const std::string& id, const std::string& policy, int repeat, const Steering& steering, std::size_t fail_at = decisions) {
        LockstepOptions options;
        options.image = image_;
        Lockstep session(scenes_.at(id),assets_,renderer_,options);
        const auto act = [&](std::size_t frame, std::size_t count, const Json& action) {
            if (!count) return;
            Json request = {{"type","act"},{"frameIndex",frame},{"steps",count}};
            request.update(action);
            if (session.respond(request.dump()).header.at("type") != "action") throw std::logic_error("Refused action");
        };
        const auto tape = "tapes/"+id+"/"+policy+"-"+std::to_string(repeat)+".json";
        auto& images = delivered[tape];
        std::string digest;
        Json held = {{"motion","none"},{"steering",0},{"throttle",0}};
        for (std::size_t i=0;i<decisions;++i) {
            images.push_back(*session.respond(R"({"type":"observe"})").image);
            digest += std::to_string(recording_checksum(images.back(),std::uint32_t(i)))+"-";
            if (i == fail_at) break;
            const Json action = {{"motion","forward"},{"steering",steering(i)},{"throttle",.8}};
            act(i*steps,delay_,held);
            act(i*steps+delay_,steps-delay_,action);
            held = action;
        }
        fs::create_directories((directory.path/tape).parent_path());
        session.tape().save(directory.path/tape,Tape::Write::create_new);
        const bool complete = fail_at == decisions;
        Json run = {{"case",id},{"policy",policy},{"repeat",repeat},{"status",complete ? "complete" : "failed"},{"decisions",std::min(fail_at,decisions)},
                    {"firstImageSha256",sha256(images.front())},{"digest",complete ? Json(marker(digest)) : Json()},
                    {"tape",tape},{"log",nullptr},{"trace32",session.tape().evaluator().at("trace32")}};
        if (!complete) run.update({{"stage","policy"},{"reason","ValueError: no idea"}});
        record["runs"].push_back(run);
    }

    void write(const Json& changed = nullptr) const {
        write_recording_file(directory.path/"runs.json",(changed.is_null() ? record : changed).dump());
    }
    PolicyRuns read(const Json& changed = nullptr) const {
        write(changed);
        return read_policy_runs(directory.path,assets_);
    }

private:
    Assets assets_;
    Camera renderer_;
    std::size_t delay_;
    ImageRequest image_;
    std::map<std::string,Json> scenes_;
};

// A long drive in a slow circle with an image every 600 steps, in no time.
inline Tape circle(const Assets& assets, std::size_t steps) {
    auto scene = room();
    scene["map"]["obstacles"] = Json::array();
    World world(scene,assets);
    Tape tape(scene,{80,60,.8},true);
    for (std::size_t i=0;i<steps;++i) {
        if (i%600 == 0) tape.record_exposure();
        world.input = {true,false,1,.01};
        world.step();
        tape.append(world);
    }
    return tape;
}

// The record of `made` with only its first policies and cases, which all
// repeat this drive.
inline Json with_drive(const Comparison& made, const Tape& tape, std::size_t cases, std::size_t policies) {
    auto record = made.record;
    const auto decisions = tape.size()/600, before = record["policies"].size();
    record["schedule"] = {{"decisions",decisions},{"steps",600},{"delay",0},{"repeats",1}};
    for (const auto& [key,count] : {std::pair{"policies",policies},std::pair{"runs",std::size_t(0)}})
        while (record[key].size() > count) record[key].erase(record[key].size()-1);
    while (record["check"]["selected"].size() > cases) record["check"]["selected"].erase(record["check"]["selected"].size()-1);
    for (std::size_t i=0;i<cases;++i)
        for (std::size_t policy=0;policy<policies;++policy) {
            auto run = made.record["runs"][before*i+policy];
            run.update({{"decisions",decisions},{"trace32",tape.evaluator().at("trace32")}});
            tape.save(made.directory.path/run["tape"].get<std::string>());
            record["runs"].push_back(run);
        }
    return record;
}

inline double ahead(std::size_t) { return 0; }
inline double around(std::size_t i) { return i < 6 ? .9 : -.9; }
}
