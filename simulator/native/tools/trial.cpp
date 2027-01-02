#include "lab/commands.hpp"
#include "lab/trial.hpp"
#include "scene/asset_loader.hpp"
#include "server/arguments.hpp"
#include "server/renderers.hpp"
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

namespace {
using namespace sim;
using namespace sim::lab;

constexpr auto trial_usage =
    "usage: native-sim-trial export TAPE OUT [--first N] [--steps N] [--stride N]\n"
    "                                      [--width W] [--height H] [--quality Q]\n"
    "                                      [--camera-rendering standard|picar|picar-v1]\n"
    "       native-sim-trial fork EPISODE OUT --cut N [--steps N] [--a edge|color] [--b edge|color]\n"
    "OUT must be new. Indices are absolute pre-step decisions. Fork defaults to 30 steps.\n";

TrialController controller(const std::string& name) {
    if (name == "edge") return edge_controller();
    if (name == "color") return color_controller();
    throw std::invalid_argument("Expected edge or color");
}

Json run(int argc, char** argv, const std::filesystem::path& asset_dir) {
    std::string mode = argv[1];
    bool exporting = mode == "export";
    if (!exporting && mode != "fork") throw std::invalid_argument(trial_usage);
    EpisodeOptions options;
    std::optional<Tape> tape;
    if (exporting) {
        tape = Tape::load(argv[2]);
        if (tape->lockstep()) options.image = tape->lockstep()->image;
    }
    std::size_t cut = 0;
    auto a = edge_controller(), b = color_controller();
    std::set<std::string> seen;
    for (int i = 4; i < argc; i += 2) {
        std::string flag = argv[i];
        if (!seen.insert(flag).second || i+1 == argc)
            throw std::invalid_argument("Duplicate option or missing value for " + flag);
        std::string value = argv[i+1];
        if (flag == "--steps") options.steps = integer_argument(value, 1, exporting ? 20000 : 600);
        else if (exporting && flag == "--first") options.first = integer_argument(value, 0, Tape::max_steps-1);
        else if (exporting && flag == "--stride") options.stride = integer_argument(value, 1, 20000);
        else if (exporting && flag == "--width") options.image.width = integer_argument(value, 80, 640);
        else if (exporting && flag == "--height") options.image.height = integer_argument(value, 60, 480);
        else if (exporting && flag == "--camera-rendering") options.image.rendering = read_rendering(value);
        else if (exporting && flag == "--quality") {
            std::size_t end = 0;
            options.image.quality = std::stod(value, &end);
            if (end != value.size()) throw std::invalid_argument("Invalid JPEG quality");
        } else if (!exporting && flag == "--cut") cut = integer_argument(value, 0, Tape::max_steps-1);
        else if (!exporting && flag == "--a") a = controller(value);
        else if (!exporting && flag == "--b") b = controller(value);
        else throw std::invalid_argument("Unknown option for " + mode + ": " + flag);
    }
    if (!exporting && !seen.count("--cut")) throw std::invalid_argument("fork requires --cut");
    auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(asset_dir));
    auto renderer = make_renderer("software");
    if (exporting) return export_episode(*tape, argv[3], assets, *renderer, options);
    return fork_episode(argv[2], argv[3], cut, options.steps ? options.steps : 30, assets, *renderer, a, b);
}
}

int sim::lab::trial_command(int argc, char** argv, const std::filesystem::path& asset_dir) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << trial_usage;
        return 0;
    }
    if (argc < 4 || !output_argument(argv[3])) {
        std::cerr << trial_usage;
        return 2;
    }
    try {
        std::cout << run(argc, argv, asset_dir).dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Native simulator trial: " << error.what() << '\n';
        return 1;
    }
}
