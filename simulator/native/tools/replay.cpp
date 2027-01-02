#include "lab/commands.hpp"
#include "lab/tape.hpp"
#include "scene/asset_loader.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
constexpr auto usage =
    "usage: native-sim-replay <run.json> [--floor-texture map|plain|wood|carpet]\n"
    "                         [--startup-lag-ms 0..5000] [--raised-floor true|false]\n"
    "                         [--drive-model ideal|rc] [--object-motion true|false]\n"
    "Verify the drive from spawn. Options also compare the same commands under changed fidelity.\n";

sim::Json overrides(int argc, char** argv) {
    sim::Json result = sim::Json::object();
    for (int i = 2; i < argc; i += 2) {
        std::string option = argv[i];
        if (i + 1 == argc) throw std::invalid_argument("Missing value for " + option);
        std::string value = argv[i+1];
        auto fields = result.size();
        if (option == "--floor-texture") result["floorTexture"] = value;
        else if (option == "--drive-model") result["driveModel"] = value;
        else if (option == "--startup-lag-ms") {
            std::size_t end = 0;
            double ms;
            try {
                ms = std::stod(value, &end);
            } catch (const std::exception&) {
                throw std::invalid_argument("Expected a number for --startup-lag-ms");
            }
            if (end != value.size() || !std::isfinite(ms)) throw std::invalid_argument("Invalid --startup-lag-ms");
            result["startupLagMs"] = ms;
        } else if (option == "--raised-floor" || option == "--object-motion") {
            if (value != "true" && value != "false") throw std::invalid_argument("Expected true or false");
            result[option == "--raised-floor" ? "raisedFloor" : "objectMotion"] = value == "true";
        } else throw std::invalid_argument("Unknown option: " + option);
        if (fields == result.size()) throw std::invalid_argument("Duplicate option: " + option);
    }
    return result;
}
}

int sim::lab::replay_command(int argc, char** argv, const std::filesystem::path& asset_dir) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    if (argc < 2) {
        std::cerr << usage;
        return 2;
    }
    try {
        auto changes = overrides(argc, argv);
        auto tape = sim::lab::Tape::load(argv[1]);
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(asset_dir));
        auto report = sim::lab::replay(tape, assets, changes);
        std::cout << report.dump(2) << '\n';
        return report.at("verified").get<bool>() ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "Native simulator replay: " << error.what() << '\n';
        return 2;
    }
}
