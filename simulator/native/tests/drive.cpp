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
    auto reversing = world;
    auto control = world.applied_input();
    control.forward = false;
    control.reverse = true;
    reversing.set_display_motion(0,control);
    views.request(world,View::follow,160);
    auto normal = wait(views,world,View::follow).rgb;
    views.request(reversing,View::follow,160);
    check(normal != wait(views,reversing,View::follow).rgb,"Missing reverse indication");
    views.request(reversing,View::front,160);
    check(rgb == wait(views,reversing,View::front).rgb,"Reverse lamp altered the sensor");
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

// Observe the actual display geometry. The caller holds the world fixed until
// wait() joins each request with its result, including the observed eye pose.
struct BodyProbe final : Renderer {
    explicit BodyProbe(const World& w) : world(w) {}
    const World& world;
    mutable CameraPose eye{};
    std::string_view id() const override { return "body-probe"; }
    LinearRgbImage render(const std::shared_ptr<const Map>& scene, const CameraPose& camera, ImageSize size) const override {
        using namespace sim::software;
        eye = camera;
        check(!scene->objects.empty() && scene->objects.back().id == "chaser","Missing display car");
        const auto& car = scene->objects.back();
        const auto& vehicle = world.configuration.vehicle;
        const auto state = world.fidelity_state();
        const auto sensor = world.camera_pose();
        const double down = sensor.projection.pitch_down;
        const Ray optical{{0,sensor.position.y,0},{0,-std::sin(down),-std::cos(down)}};
        const double scale = vehicle.radius/body_radius;
        const double cap = std::max(body_shell_height*scale,world.configuration.camera_height+camera_cap*scale);
        const double c = std::cos(state.pitch_up), s = std::sin(state.pitch_up);
        auto heading = rotate({0,-1},std::cos(car.pose.rotation),std::sin(car.pose.rotation));
        check(std::hypot(heading.x-sensor.direction.x,heading.z-sensor.direction.z) < 1e-9 &&
              car.pose.position.x == sensor.position.x && car.pose.position.z == sensor.position.z,
              "Car and sensor frames disagree");
        double width = 0, front = 0, rear = 0, height = 0;
        bool lens = false;
        bool tires[2][2]{};
        for (const auto& part : car.asset->visuals) {
            Transform transform(part.offset,part.rotation,part.pitch,part.roll);
            auto sample = [&](Vec3 vertex) {
                auto p = part.offset+transform.world_vector(vertex);
                double gap = circle_clearance({{0,0},{0,-1}},vehicle.radius,{p.x,p.z},0);
                check(gap <= 1e-9,"Display car protrudes beyond the post-contact envelope");
                width = std::max(width,std::abs(p.x));
                front = std::max(front,-p.z);
                rear = std::max(rear,p.z);
                height = std::max(height,p.y-state.lift);
            };
            if (part.mesh) {
                for (auto p : part.mesh->positions) sample(p);
            } else {
                // The box also bounds each tire and its axle before rotation.
                for (double y : {0.,part.height}) for (double x : {-.5,.5}) for (double z : {-.5,.5})
                    sample({x*part.width,y,z*part.depth});
            }
            const auto& finish = part.embedded_material.value();
            RenderPart visual{part,finish,finish.base_color,transform,{}};
            if (part.mesh) visual.mesh = std::make_shared<MeshBvh>(*part.mesh);
            check(!visual.intersect(optical,1e-7*scale,.3*scale,nullptr),"Lens looks through the car");
            if (part.shape != Shape::cylinder) continue;
            Vec3 axis = transform.world_vector({0,-1,0});
            if (part.offset.x == 0 && part.offset.z == 0) {
                check(std::abs(part.offset.y-sensor.position.y) < 1e-9 && dot(axis,optical.direction) > 1-1e-9,
                      "Lens height or optical axis");
                lens = true;
            }
            if (part.width < .10*scale) continue;
            auto hub = part.offset-axis*(part.height/2);
            double y = hub.y-state.lift;
            bool steered = -s*y+c*hub.z < 0;
            double angle = steered ? world.applied_input().steering*vehicle.max_steering_angle : 0;
            check(std::abs(axis.x-std::cos(angle)) < 1e-9 && std::abs(axis.z+c*std::sin(angle)) < 1e-9 &&
                  std::abs(c*y+s*hub.z-part.width/2) < .003*scale,"Wheel steering, lift or pitch");
            tires[steered][hub.x > 0] = true;
        }
        check(width >= (body_half_width-.002)*scale && std::min(front,rear) >= body_half_length*scale-1e-9,
              "Display car smaller than its chassis");
        for (const auto& pair : tires) check(pair[0] && pair[1],"Missing tire");
        check(lens && height <= cap+1e-9 && height >= cap-camera_cap*scale,"Missing lens or incorrect rig height");
        return {size,std::vector<double>(3*size.width*size.height)};
    }
};

void body_scale(Json config, const std::shared_ptr<const AssetCatalog>& assets) {
    config["vehicle"]["maxSteeringAngleRadians"] = 70*pi/180;
    config["fidelity"] = {{"raisedFloor",true}};
    for (double radius : {.046,.26}) {
        config["vehicle"]["radius"] = radius;
        if (radius == .046) {
            config["camera"]["height"] = .09;
            config["camera"]["pitchDownRadians"] = .18102;
        } else {
            config["camera"]["height"] = .16;
            config["camera"]["pitchDownRadians"] = .049;
        }
        World w(config,assets);
        Views views(std::make_unique<BodyProbe>(w));
        auto start = w.pose;
        for (double distance : {0.,.45,1.05}) {
            w.pose.position = {start.position.x+distance*start.direction.x,start.position.z+distance*start.direction.z};
            for (double steering : {-1.,-.5,0.,.5,1.}) {
                w.set_display_motion(0,{false,false,steering,0});
                views.request(w,View::overhead,160);
                wait(views,w,View::overhead);
            }
        }
    }
}

void sight_lines(Json config, const std::shared_ptr<const AssetCatalog>& assets) {
    config["spawn"] = {{"x",0},{"z",0},{"headingRadians",-pi/2}};
    config["vehicle"]["radius"] = body_radius;
    config["camera"]["height"] = .206;
    auto wall = [](const char* id, double x, double z, double yaw) {
        return Json{{"id",id},{"x",x},{"z",z},{"width",4},{"depth",.1},{"height",2.4},
                    {"boundary",true},{"rotationRadians",yaw}};
    };
    config["map"] = {{"columns",4},{"rows",4},{"obstacles",{wall("back",0,.4,0),wall("side",.4,0,pi/2)}}};
    auto observe = [](const World& w, View angle) {
        validate_vehicle_pose(w.pose,w.configuration.vehicle,*w.configuration.map);
        auto probe = std::make_unique<BodyProbe>(w);
        auto* result = probe.get();
        Views views(std::move(probe));
        views.request(w,angle,160);
        wait(views,w,angle);
        return result->eye;
    };
    World corner(config,assets);
    auto eye = observe(corner,View::follow).position;
    check(eye.z > .25 && eye.z < .34 && eye.y > .8,"Boom crossed rear wall");
    corner.pose.direction = {-std::sqrt(.5),-std::sqrt(.5)};
    eye = observe(corner,View::follow).position;
    check(eye.x > .25 && eye.x < .34 && std::abs(eye.x-eye.z) < 1e-9,"Boom crossed corner");

    // Travel under the drawer of the actual desk asset. The opening is
    // shorter than the usual follow-camera height but taller than the rig.
    Json desk{{"id","desk"},{"asset","studio-desk"},{"x",0},{"z",0},{"rotationRadians",0}};
    config["map"] = {{"columns",4},{"rows",4},{"instances",Json::array({desk})}};
    config["spawn"]["x"] = .60;
    config["spawn"]["z"] = .75;
    config["vehicle"]["speedUnitsPerFrame"] = .0375;
    World under(config,assets);
    check(observe(under,View::follow).position.y > .52,"Unnecessary ceiling restriction");
    under.input = {true,false,0,1};
    for (int i=0;i<20;++i) under.step();
    check(std::abs(under.pose.position.z) < 1e-9,"Drive did not reach the desk opening");
    eye = observe(under,View::follow).position;
    check(eye.y > .3 && eye.y < .52 && eye.z > .70,"Boom failed to fit beneath drawer");
    eye = observe(under,View::overhead).position;
    check(eye.y > .3 && eye.y < .52 && eye.z == under.pose.position.z,"Overhead camera obscured by drawer");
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
        sight_lines(config,assets);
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
