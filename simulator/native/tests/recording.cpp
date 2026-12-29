#include "lab/drive.hpp"
#include "lab/recording.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <chrono>
#include <cmath>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
namespace fs = std::filesystem;
using namespace sim;
using namespace sim::lab;
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Directory {
    fs::path root = fs::temp_directory_path()/new_epoch();
    Directory() { check(fs::create_directory(root),"mkdir"); }
    ~Directory() {
        std::error_code ec;
        fs::remove_all(root,ec);
    }
};

void test(Json settings, const std::shared_ptr<const AssetCatalog>& assets) {
    Directory tmp;
    settings["fidelity"] = {{"driveModel","rc"},{"startupLagMs",70}};
    Drive drive(World(settings,assets),Mode::drive);
    auto budget = camera_budget({320,240,.8,Device::pi4_busy},30);
    auto path = tmp.root/"player";
    Recording recorder(path,drive.world(),budget,make_renderer("software",1));
    drive.before_step = [&](const World& w) { return recorder.sample(w,"FOLLOW"); };
    drive.pause(true);
    auto deadline = monotonic_us()+10000000;
    while (drive.world().frame < 31 && monotonic_us() < deadline) {
        drive.single_step({true,false,true,false,false,true});
        if (recorder.waiting()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(drive.world().frame == 31 && !fs::exists(path),"capture did not finish");
    recorder.finish(*drive.tape());
    drive.before_step = {};
    drive.single_step({});
    recorder.join();
    auto manifest = read_json(path/"manifest.json");
    check(manifest.at("imageSource") == "recorded" && manifest.at("steps") == 31 &&
          manifest.at("stride") == 4 && manifest.at("capture").at("sampleHz") == 15,"episode settings");
    auto tape = Tape::load(path/"tape.json");
    World expected(settings,assets);
    auto renderer = make_renderer("software",2);
    std::ifstream observations(path/"observations.jsonl");
    for (size_t i=0;i<tape.size();++i) {
        Json row;
        observations >> row;
        check(row.at("step") == i && !row.contains("pose") && !row.contains("settings"),"row");
        if (i%4 == 0) {
            auto source = uint64_t(std::llround(i*1e6/60));
            auto& sample = row.at("sample");
            check(sample.at("sourceTimeUs") == source && sample.at("playerView") == "FOLLOW" &&
                  sample.at("availableTimeUs") == source+46852,"camera time");
            std::ifstream image(path/row.at("image").get<std::string>(),std::ios::binary);
            std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(image),{}};
            check(bytes == render_jpeg(expected,*renderer,budget.image),"pre-step sensor JPEG mismatch");
        } else check(row.at("image").is_null() && row.at("sample").is_null(),"sample stride");
        expected.input = tape.input_at(i);
        expected.step();
        if (i == 0) check(row.at("command").at("forward") && !row.at("applied").at("forward"),"actuator delay");
    }
    check(tape.size() == 31 && replay(tape,assets).at("verified"),"immutable recording prefix");
    auto fork = fork_episode(path,tmp.root/"branches",16,4,assets,*renderer);
    check(fork.at("cut") == 16 && fork.at("steps") == 4,"fork from a live frame");
}
}
int main(int, char** argv) {
    try {
        test(read_json(argv[1]),std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2])));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
