#include "server/command.hpp"
#include "server/server.hpp"
#include "server/arguments.hpp"
#include "server/renderers.hpp"
#include "scene/asset_loader.hpp"
#include <csignal>
#include <fstream>
#include <iostream>

namespace {
volatile std::sig_atomic_t running = 1;
void stop(int) { running = 0; }
}
int sim::server_command(int argc, char** argv, const std::filesystem::path& default_map,
                        const std::filesystem::path& asset_dir) {
    try {
        int port = 5064;
        auto config = default_map;
        std::string render, renderer_name = "software";
        sim::Json image_options = sim::Json::object();
        bool benchmark = false, profile = false;
        for (int i=1;i<argc;++i) {
            std::string flag = argv[i];
            if (flag == "--camera-profile") { profile = true; continue; }
            if (flag == "--benchmark") { benchmark = true; continue; }
            if (flag == "--help") {
                std::cout << "automa-native-sim [--port N] [--config FILE] [--renderer NAME] [--render FILE.jpg] [--benchmark] [--camera-mode qqvga|qvga|wide|vga] [--device native|pi4|pi4-busy] [--camera-rendering standard|picar|picar-v1] [--camera-profile]\n"; return 0;
            }
            if (i+1 >= argc) throw std::invalid_argument("Missing value for " + flag);
            if (flag == "--port") port = sim::integer_argument(argv[++i],1,65535);
            else if (flag == "--config") config = argv[++i];
            else if (flag == "--renderer") renderer_name = argv[++i];
            else if (flag == "--camera-mode") image_options["cameraMode"] = argv[++i];
            else if (flag == "--camera-rendering") image_options["rendering"] = argv[++i];
            else if (flag == "--device") image_options["device"] = argv[++i];
            else if (flag == "--render") {
                if (!output_argument(argv[i+1])) throw std::invalid_argument("Expected output path after --render");
                render = argv[++i];
            } else throw std::invalid_argument("Unknown option: " + flag);
        }
        auto image = sim::image_request(image_options);
        if (profile) {
            std::cout << sim::camera_budget(image,30).report().dump(2) << '\n';
            return 0;
        }
        auto settings = sim::read_json(config);
        auto assets = std::make_shared<const sim::AssetCatalog>(
            sim::load_asset_catalog(asset_dir));
        sim::World world(settings,std::move(assets));
        auto renderer = sim::make_renderer(renderer_name);
        if (!render.empty()) {
            auto bytes = sim::render_jpeg(world,*renderer,image);
            std::ofstream output(render,std::ios::binary);
            output.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            output.close();
            if (!output) throw std::runtime_error("Cannot write image");
            return 0;
        }
        if (benchmark) {
            world.input.forward = true; world.input.steering = .35;
            for (int i=0;i<1000;++i) world.step();
            auto start = sim::monotonic_us();
            for (int i=0;i<100000;++i) world.step();
            double steps_ms = double(sim::monotonic_us()-start)/1000;
            start = sim::monotonic_us();
            size_t bytes = 0;
            for (int i=0;i<30;++i) {
                world.step(); bytes += sim::render_jpeg(world,*renderer,image).size();
            }
            std::cout << sim::Json({{"physicsSteps",100000},{"physicsMs",steps_ms},
                {"cameraFrames",30},{"renderAndJpegMs",double(sim::monotonic_us()-start)/1000},
                {"jpegBytes",bytes}}).dump(2) << '\n'; return 0;
        }
        std::signal(SIGINT,stop); std::signal(SIGTERM,stop);
        sim::Server server(port,std::move(world),std::move(renderer),image); server.start();
        std::cout << "CHASE_UI_WS_URL=ws://127.0.0.1:" << port << "/ws/control" << std::endl;
        while (running) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Native simulator: " << error.what() << '\n'; return 1;
    }
}
