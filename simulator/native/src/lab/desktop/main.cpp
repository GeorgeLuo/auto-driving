#include "lab/desktop/application.hpp"
#include "server/arguments.hpp"
#include "server/renderers.hpp"
#include "server/server.hpp"
#include <algorithm>
#include <filesystem>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
constexpr auto usage =
    "Chase Lab [--runs-dir DIR] [--replay FILE | --listen PORT [--config FILE] | --smoke-test]\n"
    "Open the drive menu, replay commands, or watch a loopback Chase server.\n";

struct Arguments {
    fs::path replay, saves, config;
    int port = 0;
    bool smoke = false;
};

Arguments parse(int argc, char** argv) {
    Arguments args;
    for (int i=1;i<argc;++i) {
        std::string flag = argv[i];
        if (flag == "--help") { std::cout << usage; std::exit(0); }
        if (flag == "--smoke-test") { args.smoke = true; continue; }
        if (++i == argc || !*argv[i]) throw std::invalid_argument("Missing value for "+flag);
        if (flag == "--runs-dir") args.saves = argv[i];
        else if (flag == "--replay") args.replay = argv[i];
        else if (flag == "--listen") args.port = integer_argument(argv[i],1,65535);
        else if (flag == "--config") args.config = argv[i];
        else throw std::invalid_argument("Unknown option "+flag);
    }
    if ((!args.config.empty() && !args.port) ||
        int(args.port!=0)+int(!args.replay.empty())+int(args.smoke) > 1)
        throw std::invalid_argument(usage);
    return args;
}

struct Video {
    Video() {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0) throw std::runtime_error(SDL_GetError());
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

void events(Application& app) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) app.handle(event);
}

// Exercise the packaged executable and its actual resource lookup, event
// loop, presenter and render thread without writing files or opening a port.
void smoke(Application& app) {
    auto check = [](bool condition, const char* operation) {
        if (!condition) throw std::runtime_error(std::string("Desktop smoke check failed during ") + operation);
    };
    auto key = [&](SDL_Scancode code) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.scancode = code;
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
    std::cerr << "Smoke starting the manual drive\n";
    key(SDL_SCANCODE_ESCAPE); key(SDL_SCANCODE_RETURN); key(SDL_SCANCODE_P);
    key(SDL_SCANCODE_W);
    for (int i=0;i<12;++i) key(SDL_SCANCODE_PERIOD);
    show();
    const auto& config = app.world().configuration;
    check(config.fidelity.floor_texture == "wood" && config.fidelity.raised_floor &&
          config.fidelity.startup_lag_ms == 200 && config.document.at("materials").at("seed") == 852,
          "options");
    check(app.drive() && app.world().frame == 12 && app.world().last_step.signed_distance == 0,
          "startup delay");
    for (int i=0;i<18;++i) key(SDL_SCANCODE_PERIOD);
    key(SDL_SCANCODE_M); key(SDL_SCANCODE_T); key(SDL_SCANCODE_Z);
    show();
    check(app.world().frame == 30 && app.world().last_step.signed_distance > 0 &&
          app.world().fidelity_state().lift > .05,"manual drive");
    std::cerr << "Smoke cycling cameras\n";
    for (int i=0;i<3;++i) { key(SDL_SCANCODE_C); show(); }
    std::cerr << "Smoke replaying commands\n";
    key(SDL_SCANCODE_L);
    events(app);
    for (int i=0;i<30;++i) app.update(1./60);
    show();
    check(app.drive()->verified(),"replay");
    SDL_Event quit{};
    quit.type = SDL_QUIT;
    check(SDL_PushEvent(&quit) == 1,"quit request");
    events(app);
    check(!app.running(),"shutdown");
    std::cerr << "Smoke handled quit, shutting down\n";
}

void run(const Arguments& args) {
    if (args.smoke) {
        std::cerr << "Smoke initializing SDL\n";
        // A hidden software window needs no GPU-backed framebuffer.
        SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION,"0");
    }
    Video video;
    if (args.smoke) std::cerr << "Smoke creating window with " << SDL_GetCurrentVideoDriver() << '\n';
    SDL_Rect area{};
    int width = 1280;
    if (!args.smoke && SDL_GetDisplayUsableBounds(0,&area) == 0)
        width = std::clamp(std::min(area.w-40,(area.h-60)*8/5),800,width);
    std::unique_ptr<SDL_Window,decltype(&SDL_DestroyWindow)> window(SDL_CreateWindow(
        "Chase Lab",SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,width,width*5/8,
        SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE | (args.smoke ? SDL_WINDOW_HIDDEN : 0)),
        SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    SDL_SetWindowMinimumSize(window.get(),800,500);
    if (args.smoke) std::cerr << "Smoke creating software renderer\n";
    std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> display(
        SDL_CreateRenderer(window.get(),-1,args.smoke ? SDL_RENDERER_SOFTWARE : SDL_RENDERER_ACCELERATED),
        SDL_DestroyRenderer);
    if (!display) display.reset(SDL_CreateRenderer(window.get(),-1,SDL_RENDERER_SOFTWARE));
    if (!display) throw std::runtime_error(SDL_GetError());

    if (args.smoke) std::cerr << "Smoke loading app resources\n";
    auto root = resources();
    unsigned workers = std::clamp(std::thread::hardware_concurrency(),1u,args.port ? 2u : 4u);
    if (std::getenv("AUTOMA_NATIVE_RENDER_WORKERS")) workers = 0;
    Application app(display.get(),root,args.saves,make_renderer("software",workers));
    if (args.smoke) {
        std::cerr << "Smoke rendering menu preview\n";
        smoke(app);
        return;
    }
    std::unique_ptr<Server> server;
    if (args.port) {
        auto config = args.config.empty() ? root/"maps/chaser-depth-obstacles.json" : args.config;
        World world(read_json(config),app.assets());
        server = std::make_unique<Server>(args.port,std::move(world),make_renderer("software"));
        server->start();
        app.watch(server->copy_world());
        std::cout << "CHASE_UI_WS_URL=ws://127.0.0.1:" << args.port << "/ws/control" << std::endl;
    } else if (!args.replay.empty()) app.replay_file(args.replay);

    auto last = monotonic_us();
    while (app.running()) {
        auto now = monotonic_us();
        events(app);
        if (!app.running()) break;
        if (server) app.watch(server->copy_world());
        app.update(double(now-last)/1000000);
        last = now;
        app.draw();
        // A static menu or paused drive can wait for input. Never charge
        // that idle time to the first tick of a new or resumed drive.
        if (!server && app.idle()) {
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
        const auto args = parse(argc,argv);
        run(args);
        // Count success only after the view workers join and SDL has quit.
        if (args.smoke) std::cout << "Chase Lab smoke passed" << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Chase Lab: " << error.what() << '\n';
        return 1;
    }
}
