#include "lab/tape.hpp"
#include "scene/asset_loader.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using sim::Input;
using sim::Json;
using sim::World;
using sim::lab::Tape;
using sim::lab::replay;
using Assets = std::shared_ptr<const sim::AssetCatalog>;
namespace fs = std::filesystem;

void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

template<class F>
void rejects(F operation, const std::string& label) {
    try {
        operation();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("Expected rejection: " + label);
}

struct TempDir {
    fs::path path = fs::temp_directory_path() / ("tape-test-" + sim::new_epoch());
    TempDir() { check(fs::create_directory(path), "Cannot create test directory"); }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void write(const fs::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    file.close();
    check(bool(file), "Cannot write test tape");
}

std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void round_trip(const Json& config, const Assets& assets, const fs::path& path, bool enhanced) {
    World world(config, assets);
    Tape tape(world.configuration.document);
    rejects([&] { tape.append(world); }, "frame zero");
    tape.save(path);
    auto empty = Tape::load(path);
    check(empty.size() == 0 && replay(empty, assets).at("verified") == true, "Spawn-only tape");
    rejects([&] { empty.input_at(0); }, "no command at spawn");

    // The very first command may be held back by startup lag. Idle still
    // records steering and throttle. The last command changes both fields.
    std::vector<Input> commands(100, {true,false,0,1});
    commands.insert(commands.end(), 3, {false,false,.7,1});
    commands.insert(commands.end(), 12, {false,true,-.35,.61});
    commands.push_back({true,false,.12345678901234567,.4});
    std::size_t contacts = 0;
    double length = 0;
    for (auto input : commands) {
        auto before = world.pose.position;
        world.input = input;
        world.step();
        tape.append(world);
        length += std::hypot(world.pose.position.x-before.x, world.pose.position.z-before.z);
        contacts += world.last_step.contact_limited;
        if (world.frame == 1 && enhanced)
            check(world.last_step.signed_distance == 0 && tape.input_at(0).forward, "Recorded delayed command");
    }
    rejects([&] { tape.append(world); }, "duplicate frame");
    tape.save(path);
    auto bytes = read(path);
    auto doc = Json::parse(bytes);
    check(doc.at("runs").size() == 4 && doc.at("runs")[0].at(0) == 100, "Run compression");
    check(bytes.find(world.epoch) == std::string::npos && bytes.find(path.string()) == std::string::npos,
          "No epoch or output path");
    auto loaded = Tape::load(path);
    check(loaded.configuration() == config && loaded.size() == commands.size(), "Configuration and count");
    check(loaded.evaluator() == tape.evaluator(), "Evaluator round trip");
    rejects([&] { loaded.input_at(commands.size()); }, "past end");
    World second(loaded.configuration(), assets);
    Tape repeat(second.configuration.document);
    for (std::size_t i = 0; i < commands.size(); ++i) {
        auto a = loaded.input_at(i), b = commands[i];
        check(a.forward == b.forward && a.reverse == b.reverse && a.steering == b.steering &&
              a.throttle == b.throttle, "Command alignment at " + std::to_string(i));
        second.input = a;
        second.step();
        repeat.append(second);
    }
    repeat.save(path);
    check(read(path) == bytes, "Byte-identical replay including fresh epoch");
    const auto report = replay(loaded, assets);
    check(report.at("verified") == true && report.at("classification") == "non-sensor", "Replay verification");
    const auto& baseline = report.at("baseline");
    const auto& result = baseline.at("evaluator");
    check(result.at("finalPose").at("z") == world.pose.position.z && result.at("pathLength") == length &&
          baseline.at("displacement") < length, "Travel and final pose");
    check(contacts && result.at("contactLimitedSteps") == contacts &&
          result.at("simulationTimeSeconds") == world.simulation_time, "Contact and simulation time");
    check((result.at("peakLift") > 0) == enhanced && (result.at("peakAbsPitchRadians") > 0) == enhanced,
          "Platform lift and pitch");

    auto motor = replay(loaded,assets,{{"driveModel","rc"},{"rc",{{"fullSpeed",2.3}}}});
    check(motor.at("verified") && motor.at("counterfactual").at("fidelity").at("driveModel") == "rc" &&
          motor.at("separation").at("max") > .1, "RC replay under common commands");
    auto visual = replay(loaded, assets, {{"floorTexture","plain"}});
    check(visual.at("separation").at("max") == 0, "Texture alone preserves path");
    check(visual.at("counterfactual").at("fidelity").at("raisedFloor") == enhanced, "Keep other opt-ins");
    if (!enhanced) {
        // A shared contact can erase a transient separation by the final step.
        auto platform = replay(loaded, assets, {{"raisedFloor",true}});
        const auto& positions = platform.at("separation");
        check(positions.at("max") > 0 && positions.at("final") < 1e-12, "Transient separation");
        auto lag = replay(loaded, assets, {{"startupLagMs",100}});
        double expected_peak = .1 * world.configuration.fps * world.configuration.vehicle.speed;
        check(std::abs(lag.at("separation").at("max").get<double>() - expected_peak) < 1e-12,
              "100 ms separation on the initial straight");
    }
    Json changes = {{"startupLagMs",enhanced ? 0 : 100}, {"raisedFloor",!enhanced}};
    auto comparison = replay(loaded, assets, changes);
    check(comparison == replay(loaded, assets, changes), "Repeatable counterfactual");
    check(comparison.at("verified") == true && comparison.at("baseline") == baseline &&
          comparison.at("counterfactual").at("evaluator").at("simulationTimeSeconds") == world.simulation_time,
          "Same baseline and time horizon");
    const auto& gap = comparison.at("separation");
    check(gap.at("max") >= gap.at("rms") && gap.at("rms") > 0 && gap.at("final") > 0, "Lag changes path");
    rejects([&] { replay(loaded, assets, {{"fps",20}}); }, "override outside fidelity");
    rejects([&] { replay(loaded, assets, {{"startupLagMs",-1}}); }, "negative lag");
    rejects([&] { replay(loaded, assets, nullptr); }, "null overrides");
    rejects([&] { replay(loaded, assets, {{"rc",{{"drag",nullptr}}}}); }, "null nested override");
    doc["runs"][1][2] = .5; // Change idle steering without changing the trajectory.
    write(path, doc.dump());
    auto changed = replay(Tape::load(path), assets, changes);
    check(changed.at("verified") == false && changed.contains("expected") && !changed.contains("counterfactual"),
          "Detect changed controls and withhold comparison");
}

void validation(const Json& config, const Assets& assets, const fs::path& path) {
    World world(config, assets);
    Tape tape(config);
    world.step();
    world.input = {true,true,0,1};
    rejects([&] { tape.append(world); }, "conflicting directions");
    world.input = {false,false,std::numeric_limits<double>::quiet_NaN(),1};
    rejects([&] { tape.append(world); }, "nonfinite input");
    world.input = {};
    tape.append(world);
    world.configure({{"fps",30}});
    world.step();
    rejects([&] { tape.append(world); }, "configuration change");
    world.step();
    rejects([&] { tape.append(world); }, "skipped frame");
    rejects([&] { tape.save(path.parent_path()); }, "destination directory");
    tape.save(path);
    auto doc = sim::read_json(path);
    auto bad = [&](Json modified, const char* label) {
        write(path, modified.dump());
        rejects([&] { Tape::load(path); }, label);
    };
    auto field = [&](const std::string& key, const Json& value) {
        auto modified = doc;
        modified[Json::json_pointer(key)] = value;
        bad(modified, key.c_str());
    };
    field("/schemaVersion",2);
    field("/metadata","unexpected");
    field("/configuration/materials/seed",-1);
    field("/configuration/fidelity",{{"floorTexture","unknown"}});
    field("/configuration/fidelity",{{"raisedFloor",1}});
    field("/configuration/fidelity",{{"startupLagMs",5001}});
    field("/configuration/spawn/x",nullptr);
    field("/steps",Tape::max_steps+1);
    field("/steps",2);
    field("/runs/0",Json::array());
    field("/runs/0/0",0);
    field("/runs/0/0",1.0);
    field("/runs/0/0",std::numeric_limits<std::uint64_t>::max());
    field("/runs/0/1",std::numeric_limits<std::uint64_t>::max());
    field("/runs/0/2",1.01);
    field("/runs/0/3",false);
    field("/evaluator/contactLimitedSteps",2);
    field("/evaluator/finalPose/directionZ",2);
    auto outside = doc;
    outside["configuration"]["spawn"]["z"] = 999;
    write(path, outside.dump());
    rejects([&] { replay(Tape::load(path), assets); }, "invalid spawn at world construction");
    auto missing = doc;
    missing.erase("evaluator");
    bad(missing, "missing evaluator");
    write(path, "{\"schemaVersion\":1," + doc.dump().substr(1));
    rejects([&] { Tape::load(path); }, "duplicate key");
    write(path, doc.dump() + '\0');
    rejects([&] { Tape::load(path); }, "trailing NUL");
    write(path, std::string(10000, '[') + "0" + std::string(10000, ']'));
    rejects([&] { Tape::load(path); }, "deep JSON");
    std::ofstream(path, std::ios::binary).seekp(16*1024*1024).put(' ');
    rejects([&] { Tape::load(path); }, "oversized file");
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 3, "Expected default map and assets");
        TempDir out;
        auto path = out.path / "run.json";
        auto config = sim::read_json(argv[1]);
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(argv[2]));
        validation(config, assets, path);
        round_trip(config, assets, path, false);
        config["fidelity"] = Json::object();
        round_trip(config, assets, path, false);
        config["materials"]["seed"] = 4294967295u;
        config["fidelity"] = {{"floorTexture","wood"},{"startupLagMs",100},{"raisedFloor",true}};
        round_trip(config, assets, path, true);
        std::cout << "PASS: tape alignment, verification, comparison and validation\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
