#include "lab/slice.hpp"
#include "lab/trial.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class F>
void rejects(F run, const std::string& what) {
    try { run(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error("Expected rejection of "+what);
}

struct Temporary {
    fs::path root = fs::temp_directory_path()/("slice-test-"+new_epoch());
    Temporary() { check(fs::create_directory(root),"Cannot create temporary directory"); }
    ~Temporary() {
        std::error_code ignored;
        fs::remove_all(root,ignored);
    }
};

void write(const fs::path& path, const std::string& content) {
    std::ofstream out(path,std::ios::binary);
    out << content;
    check(bool(out),"Cannot write fixture");
}

void episodes(const fs::path& root, const Json& config, const fs::path& catalog) {
    auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(catalog));
    World world(config,assets);
    Tape tape(config);
    for (int i=0;i<16;++i) {
        world.input = {true,false,.1,.8};
        world.step();
        tape.append(world);
    }
    auto renderer = make_renderer("software",1);
    auto episode = root/"player", pair = root/"pair";
    EpisodeOptions options;
    options.first = 3;
    options.steps = 10;
    options.stride = 2;
    options.image = {160,120,.8};
    options.sample_metadata = [](std::size_t i) {
        return Json{{"playerView","FOLLOW"},{"sourceTimeUs",i*1000},{"availableTimeUs",i*1000+650}};
    };
    export_episode(tape,episode,assets,*renderer,options);
    auto player = read_slice(episode,0,180);
    auto& frames = player.a.frames;
    check(!player.b && frames.size() == 10 && frames.front().index == 3 && frames.back().index == 12,
          "Player absolute step range");
    check(frames[1].image.empty() && frames[1].details[6].reason.empty() &&
          frames[1].proposed.empty() && !frames[1].outcome.empty(),"Sparse frame availability");
    check(frames.front().details[0].output.find("FOLLOW") != std::string::npos &&
          frames.front().details[0].output.find("3650") != std::string::npos,"Live metadata");
    auto jpeg = slice_jpeg(player.a,0);
    check(read_jpeg(jpeg).size.width == 160,"Player color JPEG");
    rejects([&]{ slice_jpeg(player.a,1); },"unsampled image");
    check(read_slice(episode,5,2).a.frames.front().index == 5,"Lab slice offset");
    rejects([&]{ read_slice(episode,2,1); },"before episode");
    rejects([&]{ read_slice(episode,13,1); },"after episode");
    fork_episode(episode,pair,7,4,assets,*renderer);
    auto split = read_slice(pair,0,100);
    check(split.b && split.cut == 7 && split.a.frames.size() == 4 && split.b->frames.back().index == 10,
          "Automatic paired fork");
    auto& cut = split.a.frames.front();
    check(!cut.details[6].reason.empty() && cut.details[6].duration_ms && !cut.proposed.empty() &&
          !cut.requested.empty() && !cut.applied.empty(),"Branch decision evidence");
    check(slice_jpeg(split.a,0) == slice_jpeg(*split.b,0) &&
          slice_jpeg(split.a,0) == slice_jpeg(player.a,4),"Shared cut JPEG");
    check(read_slice(episode,0,100,pair/"b").a.frames.size() == 4,"Common steps clipped");
    rejects([&]{ read_slice(pair,0,1,episode); },"ambiguous fork comparison");
    write(episode/frames.front().image,"broken");
    rejects([&]{ slice_jpeg(player.a,0); },"corrupt camera bytes");
    write(episode/"evaluator.jsonl","{\"step\":4,\"classification\":\"non-sensor\"}\n");
    rejects([&]{ read_slice(episode,0,1); },"misaligned evaluator evidence");
    fs::remove(episode/"evaluator.jsonl");
    check(read_slice(episode,0,1).a.frames.front().outcome.empty(),"Missing evaluator evidence");
}

// Minimal RecordingWriter rows plus a single-step CLI report. No plugin
// source or activation needs to exist to inspect the recorded outputs.
void recordings(const fs::path& root) {
    auto run = root/"host", offline = root/"offline";
    fs::create_directories(run/"frames");
    fs::create_directories(offline/"frames");
    Json header{{"schema","automa_recording_manifest"},{"entries","manifest.jsonl"},
                {"run_id","drive"},{"host_name","sim"}};
    write(run/"manifest.json",header.dump());
    Json command{{"steering",.4},{"throttle",.6}};
    Json authority{{"proposed",command},{"authorized_output",command}};
    Json step{{"step","action"},{"duration_ms",.25},{"plugins",Json::array({{{"plugin_id","hold"},{"duration_ms",.1}}})}};
    Json first{{"run_id","drive"},{"host_name","sim"},{"frame_id","a"},{"frame_index",100},
               {"timestamp_ms",240},{"image_path","frames/a_front_camera.jpg"},
               {"control",command},{"action",{{"authority",authority}}},
               {"timing",{{"duration_ms",1.2},{"steps",Json::array({step})}}},
               {"application",{{"applied",false},{"mode","observe_only"},{"reason","observe_only"}}}};
    first["proposal"]["candidates"] = Json::array({{{"command",command},{"confidence",.81},{"reason","detour"}}});
    first["context"]["metadata"]["capture_sequence"] = 42;
    first["control_application_change"]["kept"] = 1;
    auto second = first;
    second["proposal"]["candidates"].push_back({{"reason","other"}});
    second["completed_at_ms"] = 306;
    second["control"]["application"]["delivered_at_ms"] = 315;
    second["frame_index"] = 106;
    second["frame_id"] = "b";
    second["timestamp_ms"] = 290;
    second["image_path"] = nullptr;
    second["absence_reason"] = "camera missing";
    second["application"] = command;
    second["application"]["applied"] = true;
    second["control"]["application"]["receipt"]["ack"]["payload"]["result"]["effectiveFrameIndex"] = 111;
    second["memory"]["slam_output"] = {{"features",10}};
    second["known_map"] = "fixed";
    auto rows = run/"manifest.jsonl";
    write(rows,first.dump()+"\n"+second.dump()+"\n{");
    auto loaded = read_slice(run,0,2000);
    check(!loaded.a.lab && loaded.a.frames.size() == 2,"Uncommitted tail ignored");
    auto& a = loaded.a.frames[0];
    auto& b = loaded.a.frames[1];
    check(a.index == 100 && b.index == 106 && b.time_ms-a.time_ms == 50,"Non-contiguous frame clock");
    check(a.cycle_ms == 1.2 && a.details[6].duration_ms == .25 &&
          a.details[6].output.find("hold") != std::string::npos,"Step and plugin timing");
    check(!a.proposed.empty() && !a.requested.empty() && a.applied.empty() &&
          a.details[7].reason == "observe_only" && !b.applied.empty(),"Host delivery evidence");
    check(a.details[8].output.find("unavailable") != std::string::npos &&
          b.details[8].output.find("features") != std::string::npos &&
          b.details[8].output.find("stipulated") != std::string::npos,"Map evidence distinguished");
    check(b.details[0].reason == "camera missing" && b.details[7].output.find("111") != std::string::npos,
          "Absence and receipt details");
    check(a.details[4].reason == "Candidate / detour" && b.details[4].reason.empty() &&
          b.details[4].output.find("Candidate 2 reason") != std::string::npos &&
          a.details[4].output.find("0.81") != std::string::npos,"Candidate evidence without selection");
    check(a.details[0].output.find("capture_sequence  42") != std::string::npos &&
          a.details[0].output.find("prior history.kept  1") != std::string::npos &&
          b.details[7].output.find("delivery minus completion ms  9") != std::string::npos &&
          a.details[7].output.find("delivery minus") == std::string::npos,"History and measured timing");
    check(read_slice(run,1,1).a.frames.front().index == 106,"Host offset by position");
    rejects([&]{ slice_jpeg(loaded.a,0); },"missing image");
    rejects([&]{ read_slice(run,0,0); },"zero count");
    rejects([&]{ read_slice(run,0,2001); },"excess count");
    rejects([&]{ read_slice(run,2,1); },"past committed frames");
    rejects([&]{ read_slice(run,0,1,root/"player"); },"mixed time bases");
    for (auto key : {"control","action","application","timing","memory"}) second.erase(key);
    Json record{{"position",1},{"frame_id","b"},{"frame_index",106},{"timestamp_ms",290},{"image_path",nullptr},
                {"record",{{"reason","selected"},{"command",command}}}};
    Json report{{"step","plan"},{"schema","plan_inspect"},{"frames",Json::array({record})}};
    Json manifest{{"source_id","source"},{"frames",Json::array({first,second})}};
    write(offline/"manifest.json",manifest.dump());
    write(offline/"report.json",report.dump());
    auto both = read_slice(run,0,3,offline);
    check(both.b && both.b->frames[1].details[5].reason == "selected" &&
          both.b->frames[1].requested.empty() && both.b->frames[1].applied.empty(),
          "Filtered CLI report joins the corresponding frame");
    report["frames"][0]["frame_id"] = "other";
    write(offline/"report.json",report.dump());
    rejects([&]{ read_slice(offline,1,1); },"report mismatch");
    fs::remove(offline/"report.json");
    manifest["frames"][1]["timestamp_ms"] = 291;
    write(offline/"manifest.json",manifest.dump());
    rejects([&]{ read_slice(run,0,2,offline); },"incompatible timestamps");
    check(read_slice(run,0,1,offline).a.frames.size() == 1,"Stop before mismatch");
    for (auto path : {"../other.jpg","/absolute.jpg","frames/../../out.jpg","frames/a:b.jpg","a\\b.jpg"}) {
        first["image_path"] = path;
        write(rows,first.dump()+"\n");
        rejects([&]{ read_slice(run,0,1); },"unsafe path");
    }
    first["image_path"] = "frames/image.png";
    write(rows,first.dump()+"\ninvalid\n");
    auto png = read_slice(run,0,1);
    rejects([&]{ slice_jpeg(png.a,0); },"unsupported image codec");
    rejects([&]{ read_slice(run,0,2); },"malformed selected row");
    write(rows,"{\"frame_index\":100,"+first.dump().substr(1)+"\n");
    rejects([&]{ read_slice(run,0,1); },"duplicate field");
    write(rows,std::string(45,'[')+std::string(45,']')+"\n");
    rejects([&]{ read_slice(run,0,1); },"deep JSON");
    second["timestamp_ms"] = 240;
    write(rows,first.dump()+"\n"+second.dump()+"\n");
    check(read_slice(run,0,2).a.frames.size() == 2,"Equal timestamps retain frame order");
    second["timestamp_ms"] = 239;
    write(rows,first.dump()+"\n"+second.dump()+"\n");
    rejects([&]{ read_slice(run,0,2); },"backwards time");
    write(rows,std::string(2100000,' ')+"\n");
    rejects([&]{ read_slice(run,0,1); },"oversize row");
    write(rows,first.dump()+"\n");
    std::error_code error;
    fs::create_symlink(offline/"manifest.json",run/"frames/image.png",error);
    if (!error) rejects([&]{ read_slice(run,0,1); },"linked image");
    header["entries"] = "../outside";
    write(run/"manifest.json",header.dump());
    rejects([&]{ read_slice(run,0,1); },"alternate manifest path");
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 3,"Expected default map and assets");
        Temporary files;
        episodes(files.root,read_json(argv[1]),argv[2]);
        recordings(files.root);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
