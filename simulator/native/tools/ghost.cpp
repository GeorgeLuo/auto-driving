#include "lab/commands.hpp"
#include "lab/ghost.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <iostream>
#include <string_view>

int sim::lab::ghost_command(int argc, char** argv, const std::filesystem::path& asset_dir) {
    constexpr auto usage =
        "usage: native-sim-ghost compare MAP RECORDING OUT [--receipts]\n"
        "       native-sim-ghost fit MAP TRAIN HELDOUT OUT [--receipts]\n"
        "Replay local PiRacer recording directories. OUT must be new.\n"
        "Fit requires independent motion.json in TRAIN. See docs/ghost.md.\n";
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    auto commands = sim::lab::AutomaCommands::requests;
    if (argc > 1 && std::string_view(argv[argc-1]) == "--receipts") {
        --argc;
        commands = sim::lab::AutomaCommands::piracer_receipts;
    }
    bool fit = argc == 6 && std::string_view(argv[1]) == "fit";
    if (!fit && !(argc == 5 && std::string_view(argv[1]) == "compare")) {
        std::cerr << usage;
        return 2;
    }
    try {
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(asset_dir));
        auto renderer = sim::make_renderer("software", 1);
        std::optional<std::filesystem::path> train;
        if (fit) train = argv[3];
        auto report = sim::lab::run_ghost(sim::read_json(argv[2]), argv[argc-2], argv[argc-1],
                                          assets, *renderer, train, commands);
        std::cout << report.dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Ghost: " << error.what() << '\n';
        return 1;
    }
}
