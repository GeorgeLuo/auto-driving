#include "lab/commands.hpp"
#include "lab/ghost.hpp"
#include "scene/asset_loader.hpp"
#include "server/arguments.hpp"
#include "server/renderers.hpp"
#include <iostream>
#include <string_view>

int sim::lab::ghost_command(int argc, char** argv, const std::filesystem::path& asset_dir) {
    constexpr auto usage =
        "usage: native-sim-ghost compare MAP RECORDING OUT [--receipts] [--camera-rendering standard|picar|picar-v1]\n"
        "       native-sim-ghost fit MAP TRAIN HELDOUT OUT [--receipts] [--camera-rendering standard|picar|picar-v1]\n"
        "Replay local PiRacer recording directories. OUT must be new.\n"
        "Fit requires independent motion.json in TRAIN. See docs/ghost.md.\n";
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    const bool fit = argc > 1 && std::string_view(argv[1]) == "fit";
    const int output = fit ? 5 : 4;
    if (argc <= output || (!fit && std::string_view(argv[1]) != "compare") || !output_argument(argv[output])) {
        std::cerr << usage;
        return 2;
    }
    try {
        auto commands = AutomaCommands::requests;
        std::optional<Rendering> rendering;
        for (int i=output+1;i<argc;++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--receipts" && commands == AutomaCommands::requests)
                commands = AutomaCommands::piracer_receipts;
            else if (flag == "--camera-rendering" && !rendering && i+1 < argc)
                rendering = read_rendering(argv[++i]);
            else { std::cerr << usage; return 2; }
        }
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(asset_dir));
        auto renderer = sim::make_renderer("software", 1);
        std::optional<std::filesystem::path> train;
        if (fit) train = argv[3];
        auto report = sim::lab::run_ghost(sim::read_json(argv[2]), argv[output-1], argv[output],
                                          assets, *renderer, train, commands, rendering.value_or(Rendering::standard));
        std::cout << report.dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Ghost: " << error.what() << '\n';
        return 1;
    }
}
