#include "lab/drive.hpp"
#include "lab/views.hpp"
#include "render/software/geometry.hpp"
#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace sim;
using namespace sim::lab;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

CameraFrame wait(Views& views, const World& world, View view) {
    auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
    do {
        auto result = views.take();
        if (result && result->matches(world,view,160,120) && result->step == world.frame)
            return std::move(*result);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("Missing view");
}

// A self-consistent RGB buffer can still disagree with the display texture.
struct WrongSize final : Renderer {
    std::string_view id() const override { return "wrong-size"; }
    LinearRgbImage render(const std::shared_ptr<const Map>&, const CameraPose&, ImageSize) const override {
        return {{1,1},{0,0,0}};
    }
};

void invalid_view(const World& world) {
    bool rejected = false;
    try { Views missing(nullptr); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected,"Started display worker without a renderer");

    Views views(std::make_unique<WrongSize>());
    views.request(world,View::front,160);
    try {
        wait(views,world,View::front);
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()) == "Renderer returned unexpected image dimensions") return;
        throw;
    }
    throw std::runtime_error("Mismatched display buffer accepted");
}

void views(World world) {
    auto renderer = make_renderer("software",1);
    Views views(make_renderer("software",2));
    world.input = {true,false,.1,1};
    for (int i=0;i<26;++i) world.step();
    auto before = world.native_state();
    auto rgb = render_rgb(world,*renderer,160,120);
    for (auto angle : {View::front,View::follow,View::overhead,View::rear,View::preview}) {
        views.request(world,angle,160);
        auto frame = wait(views,world,angle);
        check(frame.rgb.size() == rgb.size(),"Unexpected observer frame dimensions");
        check((frame.rgb == rgb) == (angle == View::front),"Front RGB must match sensor exclusively");
    }
    check(world.native_state() == before && rgb == render_rgb(world,*renderer,160,120),
          "Observer changed sensor or World");
    for (int i=0;i<50;++i) {
        world.step();
        views.request(world,View::follow,160);
    }
    views.request(world,View::rear,160);
    check(wait(views,world,View::rear).step == world.frame,"Display fell behind");
    views.request(world,View::overhead,320); // destruction joins even with pending work
}

// Check the actual spectator assembly in its local frame on level ground.
// The convex post-contact envelope must cover the tires even at full lock.
struct BodyProbe final : Renderer {
    explicit BodyProbe(double r) : radius(r) {}
    double radius;
    std::string_view id() const override { return "body-probe"; }
    LinearRgbImage render(const std::shared_ptr<const Map>& scene, const CameraPose&, ImageSize size) const override {
        check(!scene->objects.empty() && scene->objects.back().id == "chaser","Missing display car");
        double width = 0, front = 0, rear = 0;
        for (const auto& part : scene->objects.back().asset->visuals) {
            software::Transform transform(part.offset,part.rotation,part.pitch,part.roll);
            auto sample = [&](Vec3 vertex) {
                using namespace sim::software;
                auto p = part.offset+transform.world_vector(vertex);
                double gap = circle_clearance({{0,0},{0,-1}},radius,{p.x,p.z},0);
                check(gap <= 1e-9,"Display car protrudes beyond the post-contact envelope");
                width = std::max(width,std::abs(p.x));
                front = std::max(front,-p.z);
                rear = std::max(rear,p.z);
            };
            if (part.mesh) {
                for (auto p : part.mesh->positions) sample(p);
            } else {
                // The box also bounds each tire and its axle before rotation.
                for (double y : {0.,part.height}) for (double x : {-.5,.5}) for (double z : {-.5,.5})
                    sample({x*part.width,y,z*part.depth});
            }
        }
        double scale = radius/body_radius;
        check(width >= (body_half_width-.002)*scale && std::min(front,rear) >= body_half_length*scale-1e-9,
              "Display car smaller than its chassis");
        return {size,std::vector<double>(3*size.width*size.height)};
    }
};

void body_scale(Json config, const std::shared_ptr<const AssetCatalog>& assets) {
    for (double radius : {.046,.26}) {
        config["vehicle"]["radius"] = radius;
        config["vehicle"]["maxSteeringAngleRadians"] = 70*pi/180;
        World w(config,assets);
        Views views(std::make_unique<BodyProbe>(radius));
        for (double steering : {-1.,0.,1.}) {
            w.set_display_motion(0,{false,false,steering,0});
            views.request(w,View::overhead,160);
            wait(views,w,View::overhead);
        }
    }
}

void controls(World initial) {
    const double dt = initial.next_step_interval();
    Drive run(initial,Mode::drive);
    Keys keys;
    keys.forward = keys.left = true;
    run.advance(dt*.5,keys);
    check(run.world().frame == 0,"Partial time advanced physics");
    run.advance(dt*.5,keys);
    check(run.world().frame == 1 && run.world().input.steering > 0,"Forward / left");
    run.advance(1,keys);
    check(run.world().frame == 9,"Catch-up limit");
    run.pause(true);
    run.advance(1,keys);
    check(run.world().frame == 9 && !run.world().input.forward,"Pause clears actuation");
    keys.reverse = true;
    run.single_step(keys);
    check(run.world().frame == 10 && run.world().last_step.signed_distance == 0,
          "Conflicting directions drive the vehicle");
    keys.forward = keys.left = false;
    keys.precision = keys.right = true;
    run.single_step(keys);
    check(run.world().input.reverse && run.world().input.steering <= 0 &&
          run.world().input.throttle == .32,"Precision reverse / right");
    keys.brake = true;
    run.single_step(keys);
    check(run.world().last_step.signed_distance == 0,"Brake");
    run.pause(false);
    for (int i=0;i<100;++i) run.advance(dt,{true});
    check(run.metrics().contacts == 1,"Sustained contact counted repeatedly");
    auto tape = run.last_run();
    Drive replay(initial,Mode::replay,tape);
    Json changed = {{"startupLagMs",200},{"raisedFloor",true}};
    replay.compare(changed);
    for (size_t i=0;i<tape->size()+5;++i) replay.advance(dt,{false,true,true});
    check(replay.verified() && replay.world().frame == tape->size(),"Live input changed replay");
    check(run.metrics().survey.cells() == replay.metrics().survey.cells(),"Replay changed discovery");
    check(run.metrics().distance == replay.metrics().distance,"Replay changed path length");
    auto report = sim::lab::replay(*tape,initial.assets,changed);
    const auto& trial = *replay.comparison();
    check(trial.world.frame == replay.world().frame && trial.gap.peak > .1,"Comparison timing");
    check(trial.gap.peak == report.at("separation").at("max") &&
          trial.gap.current == report.at("separation").at("final") &&
          trial.gap.rms() == report.at("separation").at("rms"),"Desktop vs offline comparison");

    Drive sprint(initial,Mode::sprint);
    while (!sprint.finished()) sprint.advance(dt,{true});
    check(sprint.world().frame == 2700 && sprint.metrics().contacts == 1,"Sprint duration or contact");
    check(sprint.score() == sprint.metrics().survey.free_area()-2,"Sprint score");
    auto& history = sprint.metrics().history;
    check(history.size() >= 240 && history.size() <= 241,"History window");
    check(history.back().command == 1 && history.back().speed == 0 && history.back().contact,
          "Command, applied speed and contact traces");
    sprint.single_step({});
    check(sprint.world().frame == 2700,"Finished sprint advanced");
}

void comparison(Json config, const std::shared_ptr<const AssetCatalog>& assets) {
    config["fidelity"] = {{"driveModel","rc"},{"rc",{{"drag",.4},{"fullSpeed",1.5}}}};
    World world(config,assets);
    Drive run(world,Mode::drive);
    run.advance(world.next_step_interval(),{true});
    auto tape = run.last_run();
    Drive drive(world,Mode::replay,tape);
    Json change = {{"rc",{{"drag",1.}}}};
    drive.compare(change);
    auto report = replay(*tape,assets,change);
    const auto& rc = drive.comparison()->world.configuration.fidelity.rc;
    check(rc.drag == 1. && rc.full_speed == 1.5 && tape->configuration() == config &&
          report.at("counterfactual").at("fidelity").at("rc").at("fullSpeed") == 1.5,
          "Comparison lost RC tuning or modified the recorded configuration");
}

void watch(World world) {
    Drive watcher(world,Mode::watch);
    auto before = watcher.world().native_state();
    watcher.pause(true);
    watcher.advance(1,{true});
    watcher.single_step({true});
    check(!watcher.tape() && before == watcher.world().native_state(),"Player input reached watch");
    auto initial = watcher.metrics().survey.cells();
    world.input = {true,false,0,1};
    for (int i=0;i<30;++i) world.step();
    watcher.observe(world);
    check(watcher.world().frame == 30 && watcher.metrics().survey.cells() != initial,"Missed new pose");
    command(world,"reset",{});
    watcher.observe(world);
    check(watcher.metrics().survey.cells() == initial && watcher.metrics().trail.size()==1,"Stale discovery");
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 3,"Expected map and assets");
        auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        auto config = read_json(argv[1]);
        body_scale(config,assets);
        controls(World(config,assets));
        invalid_view(World(config,assets));
        comparison(config,assets);
        watch(World(config,assets));
        config["fidelity"] = {{"raisedFloor",true},{"startupLagMs",100},{"floorTexture","carpet"}};
        views(World(config,assets));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
