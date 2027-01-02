#include "lab/commands.hpp"
#include "lab/desktop/application.hpp"
#include "lab/desktop/comparison_view.hpp"
#include "lab/desktop/remote.hpp"
#include "lab/desktop/inspect.hpp"
#include "scene/asset_loader.hpp"
#include "server/arguments.hpp"
#include "server/command.hpp"
#include "server/renderers.hpp"
#include "server/server.hpp"
#include <algorithm>
#include <filesystem>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
constexpr auto default_map = "maps/chaser-depth-obstacles.json";
constexpr auto usage =
    "Chase Lab [--runs-dir DIR] [--replay FILE | --connect PORT | --listen PORT [--config FILE] | --smoke-test]\n"
    "Chase Lab --edit MAP.json [--runs-dir DIR]\n"
    "Chase Lab --inspect DIR [--from N] [--count N] [--compare DIR] [--runs-dir DIR]\n"
    "Chase Lab --inspect COMPARISON [--smoke-test] [--runs-dir DIR]\n"
    "Chase Lab --feedback DIR | --verify-feedback DIR\n"
    "Add --camera-rendering standard|picar|picar-v1 to choose the front camera of a drive or host.\n"
    "Chase Lab <command> [arguments]\n"
    "Available commands include automa-native-sim, native-sim-replay, native-sim-trial, native-sim-ghost,\n"
    "native-sim-lockstep, native-sim-check, native-sim-compare, native-sim-map.\n"
    "Pass --help after a command for its options.\n";

struct Arguments {
    fs::path replay, saves, config, inspection, compare, feedback, map;
    bool verify = false;
    int first = 0, count = 180;
    bool slice = false;
    int port = 0, connect = 0;
    bool smoke = false;
    std::optional<Rendering> rendering;
};

Arguments parse(int argc, char** argv) {
    Arguments args;
    for (int i=1;i<argc;++i) {
        std::string flag = argv[i];
        if (flag == "--help") { std::cout << usage << std::flush; std::exit(0); }
        if (flag == "--smoke-test") { args.smoke = true; continue; }
        if (++i == argc || !*argv[i]) throw std::invalid_argument("Missing value for "+flag);
        if (flag == "--runs-dir") args.saves = argv[i];
        else if (flag == "--replay") args.replay = argv[i];
        else if (flag == "--inspect") args.inspection = argv[i];
        else if (flag == "--edit") args.map = argv[i];
        else if (flag == "--feedback" || flag == "--verify-feedback") {
            if (!args.feedback.empty()) throw std::invalid_argument(usage);
            args.feedback = argv[i];
            args.verify = flag == "--verify-feedback";
        }
        else if (flag == "--compare") args.compare = argv[i];
        else if (flag == "--from") { args.first = integer_argument(argv[i],0,2147483647); args.slice = true; }
        else if (flag == "--count") { args.count = integer_argument(argv[i],1,2000); args.slice = true; }
        else if (flag == "--connect") args.connect = integer_argument(argv[i],1,65535);
        else if (flag == "--listen") args.port = integer_argument(argv[i],1,65535);
        else if (flag == "--config") args.config = argv[i];
        else if (flag == "--camera-rendering") args.rendering = read_rendering(argv[i]);
        else throw std::invalid_argument("Unknown option "+flag);
    }
    if ((!args.config.empty() && !args.port) ||
        ((args.slice || !args.compare.empty()) && args.inspection.empty()) ||
        int(args.port!=0)+int(args.connect!=0)+int(!args.replay.empty())+int(args.smoke && args.inspection.empty())+
        int(!args.inspection.empty())+int(!args.feedback.empty())+int(!args.map.empty()) > 1)
        throw std::invalid_argument(usage);
    return args;
}

struct Video {
    explicit Video(bool offscreen) {
        Uint32 flags = SDL_INIT_TIMER | (offscreen ? SDL_INIT_EVENTS : SDL_INIT_VIDEO);
        if (SDL_Init(flags) < 0) throw std::runtime_error(SDL_GetError());
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,"linear");
    }
    ~Video() { SDL_Quit(); }
};

fs::path resources() {
    std::unique_ptr<char,decltype(&SDL_free)> path(SDL_GetBasePath(),SDL_free);
    if (!path) throw std::runtime_error(SDL_GetError());
#ifdef __APPLE__
    // SDL's default bundle base is Contents/Resources.
    return path.get();
#else
    return fs::path(path.get())/"Resources";
#endif
}

#ifdef __APPLE__
// Check the relocated process as well as the linker's dependency list.
void check_libraries(const fs::path& resources) {
    const auto frameworks = fs::canonical(resources).parent_path()/"Frameworks";
    const auto count = _dyld_image_count();
    for (uint32_t i=0;i<count;++i) {
        auto path = _dyld_get_image_name(i);
        if (!path) continue;
        auto name = fs::path(path).filename().string();
        if (name.rfind("libSDL",0) == 0 || name == "SDL3" || name == "SDL2")
            throw std::runtime_error("Expected static SDL, loaded "+name);
        if (name.rfind("libjpeg",0) != 0) continue;
        std::error_code ec;
        if (!fs::equivalent(path,frameworks/name,ec))
            throw std::runtime_error("Loaded "+name+" outside the app");
        std::cerr << "Smoke verified bundled " << name << '\n';
    }
}
#endif

void events(Application& app) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) app.handle(event);
}

// Exercise the packaged executable and its actual resource lookup, event
// loop, presenter and render thread. Only save when given a runs directory.
void smoke(Application& app, bool save) {
    auto check = [](bool condition, const char* operation) {
        if (!condition) throw std::runtime_error(std::string("Desktop smoke check failed during ") + operation);
    };
    auto key = [&](SDL_Scancode code, Uint16 mods = 0) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.scancode = code;
        event.key.keysym.mod = mods;
        check(SDL_PushEvent(&event) == 1,"key input");
    };
    auto show = [&] {
        auto deadline = monotonic_us() + 10000000;
        do {
            events(app);
            app.update(0);
            if (app.current_image()) break;
            SDL_Delay(2);
            check(monotonic_us() < deadline,"image timeout");
        } while (app.running());
        check(app.running() && app.current_image(),"presentation");
        app.draw();
    };
    show();
    std::cerr << "Smoke presented the main menu\n";
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RETURN);
    for (size_t i=0;i<std::size(courses);++i) {
        key(SDL_SCANCODE_RIGHT);
        std::cerr << "Smoke loading " << courses[(i+1)%std::size(courses)].file << '\n';
        show();
        check(app.world().configuration.document.at("scenarioId") == courses[(i+1)%std::size(courses)].file,"scene change");
    }
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT); key(SDL_SCANCODE_RIGHT);
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_8); key(SDL_SCANCODE_5); key(SDL_SCANCODE_2);
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT);
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT); key(SDL_SCANCODE_RIGHT);
    for (int i=0;i<3;++i) key(SDL_SCANCODE_DOWN);
    key(SDL_SCANCODE_RIGHT);
    events(app);
    check(!app.world().configuration.fidelity.object_motion,"anchor loose objects");
    key(SDL_SCANCODE_LEFT);
    std::cerr << "Smoke starting the manual drive\n";
    key(SDL_SCANCODE_ESCAPE); key(SDL_SCANCODE_RETURN); key(SDL_SCANCODE_P);
    key(SDL_SCANCODE_W);
    for (int i=0;i<12;++i) key(SDL_SCANCODE_PERIOD);
    show();
    const auto& config = app.world().configuration;
    check(config.fidelity.object_motion && !app.world().object_motion().objects.empty() &&
          config.fidelity.floor_texture == "wood" && config.fidelity.raised_floor &&
          config.fidelity.startup_lag_ms == 200 && config.document.at("materials").at("seed") == 852,
          "options");
    check(app.drive() && app.world().frame == 12 && app.world().last_step.signed_distance == 0,
          "startup delay");
    for (int i=0;i<18;++i) key(SDL_SCANCODE_PERIOD);
    key(SDL_SCANCODE_M); key(SDL_SCANCODE_T); key(SDL_SCANCODE_Z);
    show();
    check(app.world().frame == 30 && app.world().last_step.signed_distance > 0 &&
          app.world().fidelity_state().lift > .05,"manual drive");
    std::cerr << "Smoke annotating a frozen drive\n";
    const auto frozen = app.world().native_state();
    const auto held = app.world().input_json();
    auto click = [&](int x, int y, Uint32 type = SDL_MOUSEBUTTONDOWN) {
        SDL_Event event{};
        event.type = type;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = x;
        event.button.y = y;
        check(SDL_PushEvent(&event) == 1,"feedback pointer");
    };
    key(SDL_SCANCODE_F2);
    // Point to the measured gap between requested power and travel.
    click(834,705);
    SDL_Event move{};
    move.type = SDL_MOUSEMOTION;
    move.motion.state = SDL_BUTTON_LMASK;
    for (SDL_Point point : {SDL_Point{876,698},{942,678},{924,673},{942,678}}) {
        move.motion.x = point.x;
        move.motion.y = point.y;
        check(SDL_PushEvent(&move) == 1,"feedback stroke");
    }
    click(929,690,SDL_MOUSEBUTTONUP);
    key(SDL_SCANCODE_T);
    click(500,689);
    key(SDL_SCANCODE_W); key(SDL_SCANCODE_P); key(SDL_SCANCODE_PERIOD);
    key(SDL_SCANCODE_C); key(SDL_SCANCODE_M); key(SDL_SCANCODE_R);
    SDL_Event text{};
    text.type = SDL_TEXTINPUT;
    SDL_strlcpy(text.text.text,"200 ms before motion",sizeof text.text.text);
    SDL_EventState(SDL_TEXTINPUT,SDL_ENABLE);
    check(SDL_PushEvent(&text) == 1,"feedback label");
    key(SDL_SCANCODE_RETURN);
    key(SDL_SCANCODE_Z,KMOD_CTRL);
    key(SDL_SCANCODE_Y,KMOD_CTRL);
    events(app);
    app.update(.25);
    app.draw();
    check(app.feedback_active() && app.world().native_state() == frozen && app.world().input_json() == held &&
          app.drive()->paused() && app.current_image(),"feedback isolation");
    if (save) key(SDL_SCANCODE_S,KMOD_GUI);
    key(SDL_SCANCODE_ESCAPE);
    events(app);
    check(!app.feedback_active() && app.running() && app.world().native_state() == frozen,"feedback exit");
    if (save) check(app.save(),"saving drive");
    std::cerr << "Smoke cycling cameras\n";
    for (int i=0;i<3;++i) { key(SDL_SCANCODE_C); show(); }
    std::cerr << "Smoke replaying commands\n";
    key(SDL_SCANCODE_L);
    events(app);
    for (int i=0;i<30;++i) app.update(1./60);
    show();
    check(app.drive()->verified(),"replay");
    std::cerr << "Smoke checking the Studio RC camera preview\n";
    key(SDL_SCANCODE_ESCAPE);
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RETURN);
    key(SDL_SCANCODE_LEFT); // Studio
    key(SDL_SCANCODE_TAB); key(SDL_SCANCODE_RIGHT); // RC drivetrain
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT); // PiCar rendering
    show();
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT); // PiCar lens
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT); // wide camera
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT); // Pi 4
    show();
    check(app.world().configuration.projection.fisheye_fov_degrees == 119,"camera lens");
    check(app.world().configuration.document.at("scenarioId") == "studio" &&
          app.world().configuration.fidelity.drive_model == "rc","car and video options");
    if (save) {
        std::cerr << "Smoke editing a map\n";
        key(SDL_SCANCODE_ESCAPE);
        for (int i=0;i<4;++i) key(SDL_SCANCODE_DOWN);
        key(SDL_SCANCODE_RETURN);
        show(); // the bundled maps, drawn from the packaged files
        key(SDL_SCANCODE_RETURN); // an empty room
        key(SDL_SCANCODE_B);
        key(SDL_SCANCODE_DOWN);
        for (int i=0;i<8;++i) key(SDL_SCANCODE_RIGHT);
        show();
        const auto* scene = app.editor() ? app.editor()->scene() : nullptr;
        check(scene && scene->fit().fits && scene->objects().size() == 5 && scene->modified(),"placing a box");
        const auto placed = scene->entry(4);
        check(placed.at("id") == "box" && placed.at("x") == .4,"moving a box");
        key(SDL_SCANCODE_S,KMOD_CTRL);
        key(SDL_SCANCODE_R); key(SDL_SCANCODE_P); key(SDL_SCANCODE_W);
        for (int i=0;i<20;++i) key(SDL_SCANCODE_PERIOD);
        show();
        check(app.drive() && app.world().frame == 20 && app.world().configuration.document.at("scenarioId") == "room" &&
              app.world().last_step.signed_distance > 0,"driving the edited map");
        key(SDL_SCANCODE_ESCAPE);
        show();
        check(!app.drive() && !app.editor()->scene()->modified(),"saving the edited map");
        key(SDL_SCANCODE_ESCAPE);
        show();
        check(!app.editor(),"leaving the editor");
    }
    SDL_Event quit{};
    quit.type = SDL_QUIT;
    check(SDL_PushEvent(&quit) == 1,"quit request");
    events(app);
    check(!app.running(),"shutdown");
    std::cerr << "Smoke handled quit, shutting down\n";
}

// Wait for input unless a replay or a picture is on its way.
void investigate(ComparisonView& view) {
    while (view.running()) {
        view.update();
        if (view.changed()) view.draw();
        SDL_Event event;
        if (!SDL_WaitEventTimeout(&event,view.busy() ? 4 : 250)) continue;
        do view.handle(event); while (view.running() && SDL_PollEvent(&event));
    }
}

// Go through a comparison once without a window: the first different command
// of up to four cases with both cameras, and a feedback report if asked.
void smoke(ComparisonView& view, bool save) {
    auto key = [&](SDL_Scancode code, Uint16 mods = 0) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.scancode = code;
        event.key.keysym.mod = mods;
        if (SDL_PushEvent(&event) != 1) throw std::runtime_error("Comparison smoke check lost a key");
        while (SDL_PollEvent(&event)) view.handle(event);
    };
    auto show = [&] {
        const auto deadline = monotonic_us()+30000000;
        while (!view.settled() || view.busy() || view.changed()) {
            view.update();
            if (view.changed()) view.draw();
            else SDL_Delay(1);
            if (monotonic_us() > deadline) throw std::runtime_error("Comparison smoke check timed out at "+view.describe().dump());
        }
        return view.describe();
    };
    Json seen = Json::array();
    show();
    while (seen.size() < 4) {
        key(SDL_SCANCODE_RETURN);
        seen.push_back(show());
        std::cerr << "Smoke showed " << seen.back().at("case").get<std::string>() << '\n';
        if (save && seen.size() == 1) {
            key(SDL_SCANCODE_F2);
            key(SDL_SCANCODE_S,KMOD_CTRL);
            if (!view.feedback_saved()) throw std::runtime_error("Could not save comparison feedback");
            key(SDL_SCANCODE_F2);
        }
        for (auto code : {SDL_SCANCODE_I,SDL_SCANCODE_C,SDL_SCANCODE_V,SDL_SCANCODE_END}) {
            key(code);
            show();
        }
        for (auto code : {SDL_SCANCODE_V,SDL_SCANCODE_I,SDL_SCANCODE_ESCAPE,SDL_SCANCODE_DOWN}) key(code);
        if (show().at("case") == seen.back().at("case")) break;
    }
    key(SDL_SCANCODE_ESCAPE);
    if (view.running()) throw std::runtime_error("The comparison stayed open");
    std::cout << Json{{"kind","comparison-smoke"},{"cases",std::move(seen)}}.dump() << std::endl;
}

void run(const Arguments& args) {
    const bool comparison = !args.inspection.empty() && holds_policy_runs(args.inspection);
    if (comparison && (args.slice || !args.compare.empty() || args.rendering))
        throw std::invalid_argument("A policy comparison opens as a whole with the cameras of its tapes. "
                                    "Leave out --from, --count, --compare and --camera-rendering");
    if (args.smoke && !args.inspection.empty() && !comparison) throw std::invalid_argument(usage);
    if (args.verify) {
        auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(resources()/"assets"));
        std::cout << review_feedback(args.feedback,assets).dump(2) << '\n';
        return;
    }
    if (args.smoke) std::cerr << "Smoke initializing SDL\n";
    Video video(args.smoke);
    std::unique_ptr<SDL_Window,decltype(&SDL_DestroyWindow)> window(nullptr,SDL_DestroyWindow);
    std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)> screen(nullptr,SDL_FreeSurface);
    std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> display(nullptr,SDL_DestroyRenderer);
    if (args.smoke) {
        // Exercise the same UI and textures without requiring a window
        // server, a GPU or a logged-in desktop on the build machine.
        std::cerr << "Smoke creating software renderer\n";
        screen.reset(SDL_CreateRGBSurfaceWithFormat(0,Canvas::width,Canvas::height,32,SDL_PIXELFORMAT_RGBA32));
        if (!screen) throw std::runtime_error(SDL_GetError());
        display.reset(SDL_CreateSoftwareRenderer(screen.get()));
    } else {
        SDL_Rect area{};
        int width = Canvas::width;
        if (SDL_GetDisplayUsableBounds(0,&area) == 0)
            width = std::clamp(std::min(area.w-40,(area.h-60)*8/5),800,width);
        window.reset(SDL_CreateWindow("Chase Lab",SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,
            width,width*5/8,SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE));
        if (!window) throw std::runtime_error(SDL_GetError());
        SDL_SetWindowMinimumSize(window.get(),800,500);
        display.reset(SDL_CreateRenderer(window.get(),-1,SDL_RENDERER_ACCELERATED));
        if (!display) display.reset(SDL_CreateRenderer(window.get(),-1,SDL_RENDERER_SOFTWARE));
    }
    if (!display) throw std::runtime_error(SDL_GetError());

    if (!args.smoke) SDL_StopTextInput();
    if (!args.feedback.empty()) {
        auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(resources()/"assets"));
        review_feedback(args.feedback,assets,display.get());
        return;
    }
    if (!args.inspection.empty() && !comparison) {
        inspect(display.get(),args.inspection,args.first,args.count,args.compare,args.saves);
        return;
    }
    if (args.smoke) std::cerr << "Smoke loading app resources\n";
    auto root = resources();
    unsigned workers = std::clamp(std::thread::hardware_concurrency(),1u,args.port ? 2u : 4u);
    if (std::getenv("AUTOMA_NATIVE_RENDER_WORKERS")) workers = 0;
    if (comparison) {
        auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(root/"assets"));
        ComparisonView view(display.get(),args.inspection,args.saves,std::move(assets),make_renderer("software",workers));
        if (args.smoke) smoke(view,!args.saves.empty());
        else investigate(view);
        return;
    }
    Application app(display.get(),root,args.saves,make_renderer("software",workers));
    if (args.rendering) app.set_rendering(*args.rendering);
    if (args.smoke) {
        std::cerr << "Smoke rendering menu preview\n";
        smoke(app, !args.saves.empty());
#ifdef __APPLE__
        check_libraries(root);
#endif
        return;
    }
    std::unique_ptr<Server> server;
    std::unique_ptr<RemoteView> remote;
    if (args.port) {
        auto config = args.config.empty() ? root/default_map : args.config;
        World world(read_json(config),app.assets());
        server = std::make_unique<Server>(args.port,std::move(world),make_renderer("software"),
                                          ImageRequest{640,480,.8,Device::native,args.rendering.value_or(Rendering::standard)});
        server->start();
        app.watch(server->copy_world());
        std::cout << "CHASE_UI_WS_URL=ws://127.0.0.1:" << args.port << "/ws/control" << std::endl;
    } else if (args.connect) {
        app.set_remote_rtt(0);
        remote = std::make_unique<RemoteView>(args.connect);
    } else if (!args.map.empty()) app.edit(args.map);
    else if (!args.replay.empty()) app.replay_file(args.replay,!args.rendering);

    auto last = monotonic_us();
    while (app.running()) {
        bool editing = app.feedback_active();
        events(app);
        if (!app.running()) break;
        auto now = monotonic_us();
        if (!app.feedback_active()) {
            if (server) app.watch(server->copy_world());
            if (remote) remote->poll(app);
            app.update(editing ? 0 : double(now-last)/1000000);
        }
        last = now;
        app.draw();
        // A static menu or paused drive can wait for input. Never charge
        // that idle time to the first tick of a new or resumed drive.
        if (app.feedback_active() || (!server && !remote && app.idle())) {
            SDL_Event event;
            if (SDL_WaitEventTimeout(&event,1000)) app.handle(event);
            last = monotonic_us();
            continue;
        }
        auto budget = app.drive() && !app.drive()->paused() ? 16667u : 33333u;
        auto spent = monotonic_us()-now;
        if (spent < budget) SDL_Delay(Uint32((budget-spent)/1000));
    }
}
}

int main(int argc, char** argv) {
    try {
        // The packaged research commands need the resource root but no
        // window, video subsystem, or desktop event loop.
        if (argc > 1) {
            std::string_view command(argv[1]);
            if (command == "automa-native-sim") {
                auto root = resources();
                return sim::server_command(argc-1, argv+1, root/default_map, root/"assets");
            }
            if (command == "native-sim-replay") return replay_command(argc-1, argv+1, resources()/"assets");
            if (command == "native-sim-trial") return trial_command(argc-1, argv+1, resources()/"assets");
            if (command == "native-sim-ghost") return ghost_command(argc-1, argv+1, resources()/"assets");
            if (command == "native-sim-lockstep") return lockstep_command(argc-1, argv+1, resources()/"assets");
            if (command == "native-sim-check") return check_command(argc-1, argv+1, resources()/"assets");
            if (command == "native-sim-compare") return compare_command(argc-1, argv+1, resources()/"assets");
            if (command == "native-sim-map") return map_command(argc-1, argv+1, resources()/"assets");
        }
        const auto args = parse(argc,argv);
        run(args);
        // Count success only after the view workers join and SDL has quit.
        // The comparison command reserves stdout for a single JSON document.
        if (args.smoke && args.inspection.empty()) std::cout << "Chase Lab smoke passed" << std::endl;
        return 0;
    } catch (const DocumentError& error) {
        for (const auto& problem : error.problems) std::cerr << "Chase Lab: " << problem.message << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "Chase Lab: " << error.what() << '\n';
        return 1;
    }
}
