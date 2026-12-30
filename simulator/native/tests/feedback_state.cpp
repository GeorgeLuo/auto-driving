#include "lab/feedback_state.hpp"
#include "lab/files.hpp"
#include "scene/asset_loader.hpp"
#include "server/observer.hpp"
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
void rejects(F operation) {
    try { operation(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error("Accepted invalid feedback");
}

Json capture(const fs::path& dir, const World& world, const Drive* drive = nullptr,
             bool alternate = false, bool remote = false) {
    auto before = world.native_state();
    auto input = recorded_input(world.input);
    auto state = save_feedback_state(dir,world,drive,alternate,remote);
    check(before == world.native_state() && input == recorded_input(world.input),"Capture changed world");
    auto saved = Json::parse(state.dump());
    auto read = verify_feedback_state(dir,saved,world.assets);
    for (auto key : {"mode","classification","frame","reproducible","displayed","pose","seed"})
        check(saved.at(key) == read.at(key),"Reader metadata");
    check(read.at("classification") == "non-sensor" && read.at("pose") == vehicle_pose_json(world.pose) &&
          read.at("frame") == world.frame && read.at("seed") == world.configuration.document.at("materials").at("seed"),
          "Displayed evidence");
    if (drive && drive->mode() == Mode::watch)
        check(read.at("verified").is_null() && read.at("reproducible") == false,"Verified observation");
    else check(read.at("verified") == true && read.at("reproducible") == true,"Failed local reconstruction");
    return saved;
}

void preview_and_spawn(const World& world) {
    RecordingOutput menu(fs::temp_directory_path()/new_epoch());
    const auto& dir = menu.directory();
    auto state = capture(dir,world);
    check(state.at("mode") == "preview" && state.at("preview").at("configuration") == world.configuration.document &&
          !fs::exists(dir/"tape.json"),"Preview lost active configuration");
    auto bad = state;
    bad["preview"]["configuration"]["spawn"]["x"] = 2000;
    rejects([&] { verify_feedback_state(dir,bad,world.assets); });
    rejects([&] { verify_feedback_state(dir,state,nullptr); });
    rejects([&] { save_feedback_state(dir,world,nullptr,true,false); });

    Drive drive(world,Mode::drive);
    auto zero = capture(dir,drive.world(),&drive);
    check(zero.at("mode") == "drive" && zero.at("a").at("requested").is_null(),"Fictitious spawn command");
    auto tape = std::make_shared<Tape>(Tape::load(dir/"tape.json"));
    check(tape->size() == 0,"Nonempty spawn tape");
    Drive replay(world,Mode::replay,tape);
    replay.compare({{"startupLagMs",50}});
    replay.single_step({true});
    check(replay.finished() && replay.paused() && replay.verified() && replay.world().frame == 0 &&
          !replay.comparison()->world.playing,"Empty tape should display spawn");
    rejects([&] { verify_feedback_state(dir,state,world.assets); });
    rejects([&] { save_feedback_state(dir,world,&drive,false,false); });
}

void controls(World world) {
    Drive drive(world,Mode::drive);
    auto dt = world.next_step_interval();
    drive.advance(dt,{true,false,true});
    auto last = recorded_input(drive.world().input);
    drive.pause(true);
    RecordingOutput paused(fs::temp_directory_path()/new_epoch());
    auto state = capture(paused.directory(),drive.world(),&drive);
    const auto& a = state.at("a");
    check(state.at("playing") == false && a.at("currentInput") == recorded_input(Input{}) &&
          a.at("requested") == last && a.at("applied").at("throttle") == 0 &&
          a.at("fidelity").at("lagRemainingMs") > 0 && a.at("fidelity").contains("braking"),
          "Paused command or RC lag lost");
    auto wrong_mode = state;
    wrong_mode["mode"] = "replay";
    rejects([&] { verify_feedback_state(paused.directory(),wrong_mode,world.assets); });
    drive.single_step({true,false,true});
    RecordingOutput step(fs::temp_directory_path()/new_epoch());
    auto stepped = capture(step.directory(),drive.world(),&drive);
    check(stepped.at("a").at("currentInput") == stepped.at("a").at("requested"),"Paused single step");
    drive.pause(false);
    for (int i = 0; i < 50; ++i) drive.advance(dt,{true});

    Drive player(world,Mode::replay,drive.last_run());
    RecordingOutput single(fs::temp_directory_path()/new_epoch());
    auto alone = capture(single.directory(),player.world(),&player);
    check(alone.at("b").is_null() && alone.at("separation").is_null(),"Invented comparison");
    player.compare({{"driveModel","ideal"},{"startupLagMs",0}});
    RecordingOutput start(fs::temp_directory_path()/new_epoch());
    auto initial = capture(start.directory(),player.comparison()->world,&player,true);
    check(initial.at("displayed") == "B" && Tape::load(start.directory()/"tape.json").size() == 0,
          "Captured future commands at replay spawn");
    initial["displayed"] = "A";
    rejects([&] { verify_feedback_state(start.directory(),initial,world.assets); });
    player.pause(true);
    for (int i = 0; i < 17; ++i) player.single_step({});
    const auto& b = player.comparison()->world;
    for (bool alternate : {false,true}) {
        RecordingOutput output(fs::temp_directory_path()/new_epoch());
        const auto& dir = output.directory();
        auto report = capture(dir,alternate ? b : player.world(),&player,alternate);
        auto prefix = Tape::load(dir/"tape.json");
        check(report.at("mode") == "replay" && report.at("displayed") == (alternate ? "B" : "A") &&
              report.at("tapeWorld") == "A" && report.at("b").at("configuration") == b.configuration.document &&
              report.at("separation").at("final") > 0,"Comparison provenance");
        check(prefix.configuration() == world.configuration.document && prefix.size() == 17 &&
              player.tape()->size() == 52 && prefix.evaluator() == player.executed_tape()->evaluator() &&
              replay(prefix,world.assets).at("verified") == true,"Exported the wrong tape");
        for (auto field : {"/classification","/seed","/frame","/tapeWorld","/mode","/displayed","/reproducible",
                           "/a/pose/x","/a/requested","/a/currentInput","/a/applied","/a/fidelity/braking",
                           "/b/configuration/materials/seed","/b/outcome/yawDelta","/b/pose/z","/separation/rms"}) {
            auto invalid = report;
            invalid[Json::json_pointer(field)] = nullptr;
            rejects([&] { verify_feedback_state(dir,invalid,world.assets); });
        }
        // Even a self-consistent checksum cannot replace comparison replay.
        auto invalid = report;
        invalid["b"]["configuration"]["fidelity"]["startupLagMs"] = 500;
        invalid.erase("stateFnv32");
        invalid["stateFnv32"] = recording_checksum(invalid.dump());
        rejects([&] { verify_feedback_state(dir,invalid,world.assets); });
        invalid = report;
        invalid["b"]["configuration"]["fidelity"]["floorTexture"] = "wood";
        rejects([&] { verify_feedback_state(dir,invalid,world.assets); });
        invalid = report;
        invalid["tape"] = "../tape.json";
        rejects([&] { verify_feedback_state(dir,invalid,world.assets); });
        const auto file = dir/"tape.json";
        auto altered = read_json(file);
        altered["runs"][0][3] = .5;
        write_recording_file(file,altered.dump());
        rejects([&] { verify_feedback_state(dir,report,world.assets); });
        fs::remove(file);
        rejects([&] { verify_feedback_state(dir,report,world.assets); });
        prefix.save(dir/"other.json");
        std::error_code ec;
        fs::create_symlink("other.json",file,ec);
        if (!ec) rejects([&] { verify_feedback_state(dir,report,world.assets); });
    }
}

void sprint_and_watch(const World& world) {
    Drive sprint(world,Mode::sprint);
    while (!sprint.finished()) sprint.advance(1,{true});
    RecordingOutput final(fs::temp_directory_path()/new_epoch());
    auto report = capture(final.directory(),sprint.world(),&sprint);
    check(report.at("mode") == "sprint" && report.at("evaluator").at("contactLimitedSteps") > 0 &&
          report.at("a").at("outcome").at("contactLimited") == true,"Sprint outcome");

    World host(world);
    host.input = {true,false,.5,1};
    host.step();
    host.input = {false,true,-.5,.32};
    host.command_sequence = 5;
    auto update = observer_update(host,Json::object());
    for (bool remote : {false,true}) {
        Drive watch(remote ? observer_world(update,nullptr,world.assets) : host,Mode::watch);
        RecordingOutput output(fs::temp_directory_path()/new_epoch());
        const auto& dir = output.directory();
        auto state = capture(dir,watch.world(),&watch,false,remote);
        check(state.at("mode") == "watch" && state.at("remote") == remote && state.at("observer") == update &&
              state.at("requested").is_null() && state.at("applied") == recorded_input(host.applied_input()) &&
              !state.contains("currentInput") && !fs::exists(dir/"tape.json"),"Watch leaked a command or wrote tape");
        state["requested"] = recorded_input(host.input);
        rejects([&] { verify_feedback_state(dir,state,world.assets); });
        state["requested"] = nullptr;
        state["observer"].erase("settings");
        rejects([&] { verify_feedback_state(dir,state,world.assets); });
    }
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 3,"Expected map and assets");
        auto config = read_json(argv[1]);
        auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        preview_and_spawn(World(config,assets));
        sprint_and_watch(World(config,assets));
        config["fidelity"] = {{"driveModel","rc"},{"startupLagMs",125},{"raisedFloor",true}};
        controls(World(config,assets));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
