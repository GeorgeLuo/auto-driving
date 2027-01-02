#include "lab/commands.hpp"
#include "lab/files.hpp"
#include "lab/lockstep.hpp"
#include "lab/scene.hpp"
#include "scene/asset_loader.hpp"
#include "server/arguments.hpp"
#include "server/renderers.hpp"
#include <csignal>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;

constexpr auto lockstep_usage =
    "usage: native-sim-lockstep MAP [--patch JSON]... [--tape FILE] [--max-steps N]\n"
    "                           [--format rgb8|jpeg] [--width W] [--height H] [--quality Q]\n"
    "                           [--camera-rendering standard|picar|picar-v1]\n"
    "Drive MAP from spawn with one front camera image per decision. Requests are JSON\n"
    "lines on standard input. Replies on standard output never include the map, pose or\n"
    "contact. TAPE must be new and keeps the whole drive for evaluation.\n";

struct Arguments {
    Json scene;
    fs::path tape;
    LockstepOptions options;
};

Arguments parse(int argc, char** argv) {
    Arguments args{read_scene(argv[1]),{},{}};
    auto& image = args.options.image;
    std::set<std::string> seen;
    for (int i=2;i<argc;i+=2) {
        const std::string flag = argv[i];
        if (i+1 == argc || (!seen.insert(flag).second && flag != "--patch"))
            throw std::invalid_argument("Duplicate option or missing value for "+flag);
        const std::string value = argv[i+1];
        if (flag == "--patch") {
            const auto patch = recording_json(value,32,100000);
            args.scene = varied_scene(std::move(args.scene),patch);
        } else if (flag == "--tape") {
            if (!output_argument(value)) throw std::invalid_argument("Expected a file after --tape");
            args.tape = value;
        } else if (flag == "--max-steps") args.options.max_steps = integer_argument(value,1,Tape::max_steps);
        else if (flag == "--width") image.width = integer_argument(value,ImageRequest::min_width,ImageRequest::max_width);
        else if (flag == "--height") image.height = integer_argument(value,ImageRequest::min_height,ImageRequest::max_height);
        else if (flag == "--camera-rendering") image.rendering = read_rendering(value);
        else if (flag == "--quality") {
            const Json quality = {{"quality",Json::parse(value,nullptr,false)}};
            image.quality = number(quality,"quality",ImageRequest::min_quality,ImageRequest::max_quality);
        } else if (flag == "--format") {
            if (value != "rgb8" && value != "jpeg") throw std::invalid_argument("Expected rgb8 or jpeg after --format");
            args.options.decoded = value == "rgb8";
        } else throw std::invalid_argument("Unknown option: "+flag);
    }
    // An earlier result must never pass for the outcome of this drive.
    const auto& tape = args.tape;
    if (!tape.empty() && (fs::exists(fs::symlink_status(tape)) ||
                          (tape.has_parent_path() && !fs::is_directory(tape.parent_path()))))
        throw std::invalid_argument("Expected a new tape file in an existing directory");
    return args;
}

void run(int argc, char** argv, const fs::path& asset_dir) {
    auto args = parse(argc,argv);
    auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(asset_dir));
    Lockstep session(std::move(args.scene),std::move(assets),make_renderer("software"),args.options);
    // A reader that goes away is an ordinary error, so the tape is still saved.
    std::signal(SIGPIPE,SIG_IGN);
    std::string failure;
    try {
        serve(session,std::cin,std::cout);
    } catch (const std::exception& error) {
        failure = error.what();
    }
    if (!args.tape.empty()) session.tape().save(args.tape,Tape::Write::create_new);
    if (!failure.empty()) throw std::runtime_error(failure);
}
}

int sim::lab::lockstep_command(int argc, char** argv, const fs::path& asset_dir) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << lockstep_usage;
        return 0;
    }
    if (argc < 2 || !output_argument(argv[1])) {
        std::cerr << lockstep_usage;
        return 2;
    }
    try {
        run(argc,argv,asset_dir);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Native simulator lockstep: " << error.what() << '\n';
        return 1;
    }
}
