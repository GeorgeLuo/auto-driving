// The lockstep session against the live protocol, and its limits.
#include "lab/files.hpp"
#include "lab/images.hpp"
#include "lab/lockstep.hpp"
#include "lab/slice.hpp"
#include "lab/trial.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <cmath>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
using Assets = std::shared_ptr<const AssetCatalog>;
using Camera = std::shared_ptr<const Renderer>;
namespace fs = std::filesystem;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

template<class F>
void rejects(F&& work, const char* message) {
    try { work(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error(message);
}

struct Move { int steps; const char* motion; double steering, throttle; };

Json action(uint64_t frame, const Move& move) {
    return {{"type","act"},{"frameIndex",frame},{"steps",move.steps},{"motion",move.motion},
            {"steering",move.steering},{"throttle",move.throttle}};
}

const std::vector<Move> course = {{4,"forward",.3,1}, {1,"forward",-.6,.7}, {13,"forward",-.2,1},
                                  {3,"none",.5,0}, {7,"reverse",.8,.5}, {20,"forward",0,1}};

// Each observation must equal what the live server sends for the same scene,
// commands and steps. Use another World and renderer to get that answer.
void matches_live_protocol(const Json& scene, const Assets& assets, const Camera& renderer, LockstepOptions options) {
    const auto& image = options.image;
    Lockstep session(scene,assets,renderer,options);
    World live(scene,assets);
    live.playing = false;
    const auto other = make_renderer("software",2);
    const double fps = scene.at("fps");
    uint64_t frame = 0;
    bool moved = true;
    std::vector<unsigned char> previous;
    for (const auto& move : course) {
        const auto seen = session.respond(R"({"type":"observe"})");
        const auto expected = stream_frame(live,*other,image,"live",0);
        const auto& header = seen.header;
        check(header.at("type") == "observation" && header.at("frameIndex") == frame &&
              header.at("frameIndex") == expected.at("frameIdentity").at("frameIndex") &&
              header.at("simulationTimeSeconds") == expected.at("simulationTimeSeconds") &&
              header.at("simulationTimeMs") == std::llround(1000*double(frame)/fps),"Exposure time");
        const auto jpeg = render_jpeg(live,*other,image);
        check(seen.image && *seen.image == (options.decoded ? decode_jpeg(jpeg,{image.width,image.height}) : jpeg) &&
              header.at("bytes") == seen.image->size(),"Camera differs from the live protocol");
        check(!options.decoded || seen.image->size() == size_t(image.width)*image.height*3,"RGB layout");
        check(!moved || *seen.image != previous,"Stale image after the car moved");
        previous = *seen.image;
        check(session.respond(R"({"type":"observe"})").image == seen.image,"Repeated exposure was re-rendered");

        const auto done = session.respond(action(frame,move).dump()).header;
        const Json controls = {{"motion",move.motion},{"steering",move.steering},{"throttle",move.throttle}};
        check(command(live,"set-chaser-input",controls).at("effectiveFrameIndex") == frame+1,"First step of an action");
        const auto start = vehicle_pose_json(live.pose);
        command(live,"step",{{"frames",move.steps}});
        moved = vehicle_pose_json(live.pose) != start;
        frame += move.steps;
        check(done.at("type") == "action" && done.at("frameIndex") == frame && live.frame == frame &&
              done.at("simulationTimeSeconds") == live.simulation_time,"Action length");
    }
    // The evaluator's tape holds the same drive and verifies on its own.
    check(session.tape().size() == frame && session.tape().evaluator().at("finalPose") == vehicle_pose_json(live.pose) &&
          replay(session.tape(),assets).at("verified") == true,"Evaluator tape");
}

std::string key_list(const Json& header) {
    std::string keys;
    for (const auto& [key,value] : header.items()) keys += key+" ";
    return keys;
}

void refusals(const Json& scene, const Assets& assets, const Camera& renderer) {
    Lockstep session(scene,assets,renderer,{{80,60,.8}});
    session.respond(action(0,{5,"forward",.4,1}).dump());
    const auto before = session.respond(R"({"type":"observe"})");
    const auto trace = session.tape().evaluator();
    auto with = [&](const char* key, const Json& value) {
        auto request = action(5,{4,"forward",0,1});
        request[key] = value;
        return request.dump();
    };
    auto without = [&](const char* key) {
        auto request = action(5,{4,"forward",0,1});
        request.erase(key);
        return request.dump();
    };
    const std::string padding(Lockstep::max_request,' ');
    for (const auto& request : std::vector<std::string>{"","{","[]","null","observe",R"({"type":"observe"} {})","{\"type\":\"obs\xff\"}",
            R"({"type":"observe","type":"close"})",R"({"type":"observe","pose":true})",R"({"type":"close","frameIndex":5})",
            R"({"type":"native-state"})",R"({"type":"configure"})",R"({"type":5})","{}",padding+R"({"type":"observe"})",
            with("steps",0),with("steps",601),with("steps",-1),with("steps",2.5),with("steps","4"),with("steps",1e30),
            with("motion","left"),with("motion",1),with("steering",1.01),with("steering",nullptr),with("throttle",-.1),
            with("throttle",1.5),with("frameIndex",-5),with("frameIndex",5.0),with("frames",4),with("seed",3),
            without("frameIndex"),without("steps"),without("motion"),without("steering"),without("throttle")}) {
        const auto reply = session.respond(request);
        check(reply.header.at("type") == "error" && reply.header.at("code") == "invalid_request" &&
              reply.header.at("frameIndex") == 5 && !reply.image,"Accepted "+request.substr(0,60));
    }
    for (uint64_t frame : {uint64_t{0},uint64_t{4},uint64_t{6},UINT64_MAX})
        check(session.respond(action(frame,{4,"forward",0,1}).dump()).header.at("code") == "stale_frame","Stale action");
    const auto after = session.respond(R"({"type":"observe"})");
    check(after.header == before.header && after.image == before.image && session.tape().evaluator() == trace,
          "A refused request changed the drive");
    session.respond(action(5,{1,"none",0,0}).dump());
    const auto idle = session.respond(R"({"type":"observe"})");
    check(idle.image && idle.image != before.image && idle.header.at("frameIndex") == 6,
          "An idle step reused the previous exposure");

    // An action that would pass the limit does not run in part.
    LockstepOptions limited;
    limited.image = {80,60,.8};
    limited.max_steps = 10;
    Lockstep bounded(scene,assets,renderer,limited);
    bounded.respond(action(0,{8,"forward",0,1}).dump());
    const auto end = bounded.respond(action(8,{3,"forward",0,1}).dump()).header;
    check(end.at("type") == "closed" && end.at("reason") == "step_limit" && end.at("frameIndex") == 8 &&
          bounded.closed() && bounded.tape().size() == 8,"Step limit");
    rejects([&] { bounded.respond(R"({"type":"observe"})"); },"Request accepted after the end");
}

// Everything a driver can learn from a session, spelled out.
void camera_only(Json scene, const Assets& assets, const Camera& renderer) {
    scene["scenarioId"] = "private-name";
    scene["spawn"] = {{"x",0},{"z",1},{"headingRadians",-pi/2}}; // right in front of a block
    Lockstep session(scene,assets,renderer,{{80,60,.8}});
    std::string text = session.ready().dump();
    check(key_list(session.ready()) == "format height stepSeconds type version width ","Ready fields");
    const std::string stamp = "frameIndex simulationTimeMs simulationTimeSeconds type ";
    const auto seen = session.respond(R"({"type":"observe"})").header;
    const auto blocked = session.respond(action(0,{60,"forward",0,1}).dump()).header;
    const auto refused = session.respond(action(0,{60,"forward",0,1}).dump()).header;
    const auto closed = session.respond(R"({"type":"close"})").header;
    check(session.tape().evaluator().at("contactLimitedSteps") > 0,"The probe never touched anything");
    check(key_list(seen) == "bytes "+stamp && key_list(blocked) == stamp &&
          key_list(refused) == "code frameIndex message simulationTimeMs simulationTimeSeconds type " &&
          key_list(closed) == "frameIndex reason simulationTimeMs simulationTimeSeconds type ","Reply fields");
    for (const auto& header : {seen,blocked,refused,closed}) text += header.dump();
    for (const char* truth : {"private","contact","pose","seed","block","fps","native-software"})
        check(text.find(truth) == text.npos,std::string("The stream reveals ")+truth);
}

std::string transcript(const Json& scene, const Assets& assets, const Camera& renderer, const std::string& requests) {
    Lockstep session(scene,assets,renderer,{{80,60,.8}});
    std::istringstream input(requests);
    std::ostringstream output;
    serve(session,input,output);
    return output.str();
}

void serving(const Json& scene, const Assets& assets, const Camera& renderer) {
    const std::string observe = R"({"type":"observe"})", close = R"({"type":"close"})";
    std::string requests = observe+"\n"+action(0,{5,"forward",.5,1}).dump()+"\r\n"+observe+"\n\n"+
        std::string(3*Lockstep::max_request,'x')+"\n"+observe+"\n"+close+"\n"+observe+"\n";
    const auto sent = transcript(scene,assets,renderer,requests);
    check(sent == transcript(scene,assets,make_renderer("software",3),requests),"Two sessions sent different bytes");
    std::vector<Json> headers;
    std::vector<std::string> images;
    for (size_t at=0;at<sent.size();) {
        const auto end = sent.find('\n',at);
        headers.push_back(Json::parse(sent.substr(at,end-at)));
        const size_t bytes = headers.back().value("bytes",0);
        images.push_back(sent.substr(end+1,bytes));
        at = end+1+bytes;
    }
    std::string types;
    for (const auto& header : headers) types += header.at("type").get<std::string>()+" ";
    check(types == "ready observation action observation error error observation closed ","Reply order: "+types);
    check(images[1] != images[3] && images[3] == images[6],"Framed images");

    // A line of exactly the limit is accepted and one more byte is not.
    for (size_t extra : {size_t{0},size_t{1}}) {
        const auto text = transcript(scene,assets,renderer,std::string(Lockstep::max_request-close.size()+extra,' ')+close+"\n");
        check((text.find("closed") != text.npos) == (extra == 0) && (text.find("error") != text.npos) == (extra == 1),"Line limit");
    }
    // Input can stop between requests, but never inside one.
    check(transcript(scene,assets,renderer,observe+"\n").size() > 80*60*3,"Input closed between requests");
    for (const auto& broken : {close,observe+"\n"+close,std::string(2*Lockstep::max_request,' ')})
        rejects([&] { transcript(scene,assets,renderer,broken); },"Truncated request accepted");
    Lockstep session(scene,assets,renderer,{{80,60,.8}});
    std::istringstream input(action(0,{5,"forward",0,1}).dump()+"\n");
    std::ostringstream unread;
    unread.setstate(std::ios::badbit);
    rejects([&] { serve(session,input,unread); },"Closed output ignored");
    check(session.tape().size() == 0,"Drove on without a reader");
}

// Sessions may share a renderer. Neither its caches nor a displaced prop of
// one drive can reach another.
void isolation(Json scene, const Assets& assets, const Camera& renderer) {
    scene["fidelity"] = {{"objectMotion",true}};
    const auto other = varied_scene(scene,{{"materials",{{"seed",99u}}},{"spawn",{{"headingRadians",-2.0}}},
                                           {"fidelity",{{"objectMotion",false},{"driveModel","rc"}}}});
    LockstepOptions options;
    options.image = {80,60,.8,Device::native,Rendering::picar};
    auto run = [&](std::vector<Lockstep*> sessions) {
        std::vector<std::vector<unsigned char>> seen(sessions.size());
        for (uint64_t frame=0;frame<60;frame+=10)
            for (size_t i=0;i<sessions.size();++i) {
                sessions[i]->respond(action(frame,{10,"forward",i ? .3 : 0.,1}).dump());
                const auto image = sessions[i]->respond(R"({"type":"observe"})").image;
                seen[i].insert(seen[i].end(),image->begin(),image->end());
            }
        return seen;
    };
    Lockstep a(scene,assets,renderer,options), b(other,assets,renderer,options);
    const auto mixed = run({&a,&b});
    Lockstep alone(scene,assets,make_renderer("software",1),options);
    check(run({&alone})[0] == mixed[0] && alone.tape().evaluator() == a.tape().evaluator(),"Another session changed a drive");
    const auto moved = replay(a.tape(),assets).at("baseline");
    check(moved.contains("objectMotion") && moved.at("objectMotion").at("revision") > 0,"The probe moved no prop");
    Lockstep again(scene,assets,renderer,options);
    check(run({&again})[0] == mixed[0],"A new session started from an old scene");
}

// The tape leads to the existing tools. An exported episode has the images
// that the driver saw and adds the evaluator rows that it did not.
void evaluation(const Json& scene, const Assets& assets, const Camera& renderer) {
    LockstepOptions options;
    options.image = {160,120,.7,Device::native,Rendering::picar};
    options.decoded = false;
    Lockstep session(scene,assets,renderer,options);
    std::vector<std::vector<unsigned char>> seen;
    for (uint64_t frame=0;frame<40;frame+=8) {
        seen.push_back(*session.respond(R"({"type":"observe"})").image);
        session.respond(action(frame,{8,"forward",.2,1}).dump());
    }
    const auto work = fs::temp_directory_path()/new_epoch();
    fs::create_directories(work);
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code error; fs::remove_all(path,error); } } cleanup{work};
    session.tape().save(work/"tape.json");
    EpisodeOptions episode;
    episode.stride = 8;
    episode.image = options.image;
    const auto replayed = Tape::load(work/"tape.json");
    check(replayed.lockstep() && !replayed.lockstep()->decoded &&
          replayed.lockstep()->frames == std::vector<std::uint32_t>({0,8,16,24,32}),"Exposure history");
    auto report = export_episode(replayed,work/"episode",assets,*renderer,episode);
    check(report.at("controller") == "lockstep" && report.at("kind") == "lockstep","Mislabeled drive");
    check(read_slice(work/"episode",8,8).a.source == "lockstep / rerendered","Lost source in inspector");
    check(fork_episode(work/"episode",work/"fork",8,2,assets,*renderer,edge_controller(),color_controller())
          .at("verified") == true,"Could not fork a lockstep drive");
    auto changed = read_json(work/"tape.json");
    changed["lockstep"]["frames"][2] = 15;
    write_recording_file(work/"changed.json",changed.dump());
    rejects([&] { Tape::load(work/"changed.json"); },"Changed camera history accepted");
    for (size_t i=0;i<seen.size();++i)
        check(read_recording_file<std::vector<unsigned char>>(work/"episode"/episode_image(8*i),1<<20) == seen[i],
              "The exported episode shows another image");
}

void scenes(const Json& scene, const Assets& assets, const Camera& renderer) {
    const auto dim = varied_scene(scene,{{"map",{{"light",{{"lux",20}}}}},{"materials",{{"seed",5u}}}});
    check(dim.at("map").at("light").at("lux") == 20 && dim.at("map").at("obstacles") == scene.at("map").at("obstacles") &&
          dim.at("materials").at("floor") == scene.at("materials").at("floor"),"Patch replaced too much");
    for (const Json& patch : {Json(),Json::array(),Json("dim"),Json{{"fidelity",nullptr}},Json{{"map",{{"light",{{"lux",nullptr}}}}}}})
        rejects([&] { varied_scene(scene,patch); },"Patch accepted");
    for (const Json& patch : {Json{{"weather","fog"}},Json{{"fps",0}},Json{{"camera",{{"fov",80}}}},Json{{"vehicle",{{"radius",3}}}}})
        rejects([&] { Lockstep(varied_scene(scene,patch),assets,renderer); },"Invalid scene accepted");
    rejects([&] { Lockstep(Json::array(),assets,renderer); },"Scene of the wrong type accepted");
    rejects([&] { Lockstep(scene,assets,renderer,{{79,60,.8}}); },"Small image accepted");
    // The drive starts at spawn. A tour that no longer fits must not matter.
    auto blocked = scene;
    blocked["tour"] = {{"x",.15},{"z",.1},{"headingRadians",0},{"steering",0}};
    rejects([&] { World(blocked,assets); },"Expected a blocked tour");
    Lockstep(blocked,assets,renderer);
}
}

int main(int, char** argv) {
    try {
        const fs::path map = argv[1];
        const auto scene = read_json(map);
        const Assets assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        const Camera renderer = make_renderer("software",1);
        auto other = [&](const char* name) { return read_json(map.parent_path()/name); };
        const ImageRequest small{160,120,.8};
        matches_live_protocol(scene,assets,renderer,{small,true});
        matches_live_protocol(scene,assets,renderer,{{200,90,.5},false});
        matches_live_protocol(varied_scene(other("room-run6.json"),{{"fps",50},{"camera",{{"fisheyeFovDegrees",119}}},
            {"map",{{"light",{{"lux",20}}}}}}),assets,renderer,{{160,120,.75,Device::native,Rendering::picar},true});
        matches_live_protocol(varied_scene(other("studio.json"),{{"fps",144},{"fidelity",{{"driveModel","rc"},
            {"startupLagMs",35},{"raisedFloor",true}}}}),assets,renderer,{{160,120,.8,Device::native,Rendering::picar_v1},false});
        refusals(scene,assets,renderer);
        camera_only(scene,assets,renderer);
        serving(scene,assets,renderer);
        isolation(other("room-run6.json"),assets,renderer);
        evaluation(other("studio.json"),assets,renderer);
        scenes(scene,assets,renderer);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
