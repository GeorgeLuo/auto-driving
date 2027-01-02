#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace {
using namespace sim;
using Catalog = std::shared_ptr<const AssetCatalog>;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
void close(double actual, double expected, const std::string& label) {
    check(std::abs(actual-expected)<1e-10,label+": "+std::to_string(actual)+" != "+std::to_string(expected));
}
template<class F> void rejects(F operation) {
    try { operation(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("Invalid fidelity settings accepted");
}
void drive(World& world, const char* motion, double throttle = 1) {
    command(world,"set-chaser-input",{{"motion",motion},{"throttle",throttle}});
}

void configuration(Json config, const Catalog& assets) {
    World world(config,assets);
    check(world.configuration.document==config && !world.native_state().contains("fidelity"),"Default shape");
    const auto& f = world.configuration.fidelity;
    check(f.floor_texture=="map" && !f.raised_floor && f.startup_lag_ms==0,"Default values");
    auto ack = command(world,"configure",{{"fidelity",{{"raisedFloor",true},{"startupLagMs",5000}}}});
    check(ack.at("effectiveFrameIndex")==1 && ack.at("configurationRevision")==1,"Deferred configure");
    world.configure({{"fidelity",{{"floorTexture","wood"}}}});
    check(!f.raised_floor && !world.configuration.map->raised_floor,"No premature geometry");
    const auto pending = world.native_state();
    for (const Json& value : std::vector<Json>{
             nullptr,42,"wood",Json::array(),{{"extra",nullptr}},{{"floorTexture",nullptr}},
             {{"floorTexture",3}},{{"floorTexture","Wood"}},{{"floorTexture","wood "}},
             {{"raisedFloor",1}},{{"raisedFloor",nullptr}},{{"raisedFloor","false"}},
             {{"startupLagMs",-1}},{{"startupLagMs",5000.1}},{{"startupLagMs",nullptr}},
             {{"startupLagMs",false}},{{"startupLagMs","30"}},
             {{"startupLagMs",std::numeric_limits<double>::infinity()}},
             {{"startupLagMs",std::numeric_limits<double>::quiet_NaN()}}}) {
        config["fidelity"] = value;
        rejects([&]{ World invalid(config,assets); });
        rejects([&]{ world.configure({{"fidelity",value}}); });
        check(world.native_state()==pending,"Invalid patch changed pending settings");
    }
    world.step();
    check(world.revision==1 && f.raised_floor && f.floor_texture=="wood" && f.startup_lag_ms==5000,
          "Patches merge on one tick");
    world.playing = false;
    auto before = world.native_state();
    rejects([&]{ world.configure({{"fidelity",{{"raisedFloor",false},{"unknown",1}}}}); });
    check(before==world.native_state(),"Invalid paused patch changed settings");
    world.configure({{"fidelity",{{"raisedFloor",false}}}});
    check(!world.configuration.map->raised_floor && world.frame==1 && world.revision==2,"Paused removal");
}

void delay(Json config, const Catalog& assets, const Renderer& renderer) {
    config["fps"] = 20;
    config["fidelity"] = {{"startupLagMs",125}};
    World world(config,assets);
    world.playing = false;
    double speed = world.configuration.vehicle.speed;
    auto state = [&] { return world.fidelity_state(); };
    drive(world,"forward");
    world.step();
    close(state().lag_remaining_ms,75,"First tick");
    close(state().applied_speed,0,"Rest");
    check(world.applied_command_sequence==1 && world.input.forward,"Command accepted during lag");
    auto before = world.native_state();
    auto capture_result = capture(world,renderer,{160,120,.8});
    auto stream = stream_frame(world,renderer,{160,120,.8},"test",0);
    const auto& sensor = stream.at("sensor");
    check(before==world.native_state() && sensor==capture_result.at("sensor") &&
          sensor.size()==1 && sensor.at("image").size()==5,"Passive sensor capture");
    require_keys(sensor.at("image"),{"contentType","rendererId","width","height","dataUrl"});
    close(before.at("fidelity").at("lagRemainingMs"),75,"Non-sensor telemetry");
    drive(world,"forward",.5);
    world.step();
    close(state().lag_remaining_ms,25,"Repeated direction");
    close(world.pose.position.z,config.at("spawn").at("z"),"No creep");
    world.step();
    close(world.last_step.signed_distance,speed*.25,"Half tick at half throttle");
    close(state().applied_speed,speed*5,"Mean applied speed");
    drive(world,"reverse");
    world.step();
    close(state().lag_remaining_ms,75,"Reversal delay");
    close(world.last_step.signed_distance,0,"No forward carry-over");
    drive(world,"forward");
    world.step();
    close(state().lag_remaining_ms,75,"Reversal while waiting");
    drive(world,"none");
    command(world,"step",{{"frames",4}});
    close(state().lag_remaining_ms,0,"Neutral cancels waiting");
    close(world.pose.position.z,config.at("spawn").at("z").get<double>()-speed*.25,"No queued actuation");
    drive(world,"reverse");
    command(world,"step",{{"frames",3}});
    close(world.last_step.signed_distance,-speed*.5,"Reverse launch");
    drive(world,"reverse",0);
    world.step();
    close(state().applied_speed,0,"Immediate stop");
    drive(world,"reverse");
    world.step();
    close(state().lag_remaining_ms,75,"Restart after zero throttle");
    world.playing = true;
    world.configure({{"fps",40},{"fidelity",{{"floorTexture","plain"}}}});
    world.step();
    close(state().lag_remaining_ms,50,"FPS patch preserves elapsed time");
    world.playing = false;
    world.configure({{"fidelity",{{"startupLagMs",87.5}}}});
    close(state().lag_remaining_ms,12.5,"Paused lag edit");
    world.step();
    close(state().applied_speed,-speed*20,"New interval, partial engagement");
    world.configure({{"fps",20},{"vehicle",{{"speedUnitsPerFrame",0}}}});
    close(state().applied_speed,-speed*20,"Readout uses previous tick duration");
    world.step();
    close(state().applied_speed,0,"Zero drive speed");
    world.configure({{"vehicle",{{"speedUnitsPerFrame",speed}}}});
    world.step();
    close(state().lag_remaining_ms,37.5,"Restart after disabled drive");
    world.configure({{"fidelity",{{"startupLagMs",0}}}});
    world.step();
    close(world.last_step.signed_distance,-speed,"Disabling delay");
    world.configure({{"fidelity",{{"startupLagMs",125}}}});
    world.start_tour({{"steering",0}});
    world.step();
    close(state().lag_remaining_ms,75,"Tour starts from rest");
    for (const auto& id : {"reset","load-map"}) {
        auto epoch = world.epoch;
        command(world,id,config);
        check(world.epoch!=epoch && world.frame==0 && !world.input.forward && !world.playing,"Epoch change");
        close(state().lag_remaining_ms,0,"No inherited lag");
        close(state().applied_speed,0,"No inherited speed");
        drive(world,"forward");
        world.step();
        close(state().lag_remaining_ms,75,"Fresh delay");
    }
    config["fps"] = 60;
    config["fidelity"]["startupLagMs"] = 200;
    World exact(config,assets);
    drive(exact,"forward");
    for (int i=0;i<12;++i) exact.step();
    check(exact.fidelity_state().lag_remaining_ms==0 && exact.pose.position.z==config["spawn"]["z"],
          "12 full stationary ticks");
    exact.step();
    close(exact.last_step.signed_distance,speed,"No extra tick at an exact boundary");
}

void textures(Json config, const Catalog& assets, const Renderer& renderer) {
    config["map"]["obstacles"] = Json::array();
    World world(config,assets);
    world.playing = false;
    auto pixels = [&] { return render_rgb(world,renderer,160,120); };
    auto select = [&](const char* mode) {
        world.configure({{"fidelity",{{"floorTexture",mode}}}});
        return pixels();
    };
    const auto original = pixels();
    const auto plain = select("plain");
    auto wood = select("wood");
    auto carpet = select("carpet");
    check(original!=plain && original!=wood && original!=carpet && plain!=wood &&
          plain!=carpet && wood!=carpet,"Distinct floor pixels");
    check(original==select("map"),"Original material restored");
    for (auto mode : {"plain","wood","carpet"}) {
        auto first = select(mode);
        world.configure({{"materials",{{"seed",23u}}}});
        auto second = pixels();
        auto changed = std::inner_product(first.begin(),first.end(),second.begin(),0,
                                          std::plus<int>(),std::not_equal_to<unsigned char>());
        std::cout<<mode<<" seed 0 vs 23 changed "<<changed<<" / "<<first.size()<<" channels\n";
        check(std::string(mode)=="plain" ? changed==0 : changed>10000,"Seed sensitivity");
        world.configure({{"materials",{{"seed",0u}}}});
        check(first==pixels(),"Seed reproducibility");
    }
}

// A vertical center ray narrowly clipped before/after the expected elevation
// must alternate between sky and mat, independently of vehicle motion.
void surface(Json config, const Catalog& assets, const Renderer& renderer) {
    config["map"]["obstacles"] = Json::array();
    config["fidelity"] = {{"raisedFloor",true}};
    World world(config,assets);
    const auto& map = world.configuration.map;
    for (auto [distance,height] : {std::pair{.45,.03},{.75,.06},{1.10,.015}}) {
        CameraPose camera{{.013,1,3.05-distance},{0,-1},{pi/2,70,.01,1,0}};
        auto hit = [&](double far) {
            camera.projection.far = far;
            auto image = renderer.render(map,camera,{1,1});
            return image.channels[0]!=map->materials.at("sky").base_color[0];
        };
        check(!hit(1-height-1e-6) && hit(1-height+1e-6),"Visible mesh height");
    }
    world.pose.position = {.30,2.30};
    world.pose.direction = {-1,0};
    close(world.fidelity_state().lift,.03,"Side approach");
    world.playing = false;
    world.configure({{"fidelity",{{"raisedFloor",false}}}});
    close(world.fidelity_state().lift,0,"Immediate drop");
    world.configure({{"fidelity",{{"raisedFloor",true}}}});
    close(world.camera_pose().position.y,.19,"Immediate lift");

    // A nominal endpoint just over the crest can still be on the plateau
    // once wheel travel up the first slope has been accounted for.
    config["vehicle"]["speedUnitsPerFrame"] = .951;
    World crest(config,assets);
    drive(crest,"forward");
    crest.step();
    close(crest.last_step.signed_distance,.951-(std::hypot(.2,.06)-.2),"Stop on plateau");

    config["vehicle"]["speedUnitsPerFrame"] = 1.5;
    World fast(config,assets);
    drive(fast,"forward");
    fast.step();
    close(fast.last_step.signed_distance,1.5-2*(std::hypot(.2,.06)-.2),"Two bevels in one step");
    drive(fast,"reverse");
    fast.step();
    close(fast.pose.position.z,3.05,"Reverse traversal");
}

void swept_contact(Json config, const Catalog& assets) {
    // Both endpoints clear the box. Check a near miss and a mid-sweep
    // strike on the diagonal face, with and without the raised pad.
    config["map"]["obstacles"] = Json::array({{
        {"id","corner"}, {"x",.6}, {"z",1.5}, {"width",.6}, {"depth",.6},
        {"height",1}, {"boundary",false}, {"rotationRadians",pi/4}
    }});
    config["vehicle"]["speedUnitsPerFrame"] = 3.;
    config["vehicle"]["radius"] = .2;
    for (bool raised : {false,true}) {
        config["fidelity"] = {{"raisedFloor",raised}};
        auto& x = config["map"]["obstacles"][0]["x"];
        x = .6;
        World pass(config,assets);
        drive(pass,"forward");
        pass.step();
        check(!pass.last_step.contact_limited && pass.pose.position.z<.1,"Clear rotated corner");
        x = .5;
        World world(config,assets);
        drive(world,"forward");
        world.step();
        check(world.last_step.contact_limited,"Swept through a rotated corner");
        // Project the .201 x .136 half-core and .034 rounding on the 45° normal.
        double extent = (.201+.136+std::sqrt(2.)*.034)*.2/.26;
        close(world.pose.position.z,1.5+.3*std::sqrt(2.)-.5+extent,"First contact on rotated corner");
        world.step();
        close(world.last_step.signed_distance,0,"No creep through corner");
    }
}

void traversal(Json config, const Catalog& assets, const Renderer& renderer, int contact_step) {
    World flat(config,assets);
    config["fidelity"] = {{"floorTexture","map"},{"raisedFloor",false},{"startupLagMs",0}};
    World defaults(config,assets);
    config["fidelity"]["raisedFloor"] = true;
    World raised(config,assets);
    auto original = render_rgb(flat,renderer,160,120);
    check(original==render_rgb(defaults,renderer,160,120),"Exact RGB with explicit defaults");
    check(original!=render_rgb(raised,renderer,160,120),"Visible at spawn");
    for (auto* world : {&flat,&defaults,&raised}) drive(*world,"forward");

    double peak = 0, up = 0, down = 0;
    int first = 0, last = 0;
    bool slower = false;
    const auto& origin = config.at("spawn");
    double scale = config.at("scenarioId")=="room-run6" ? .72 : 1.;
    for (int i=1;i<=contact_step && !raised.last_step.contact_limited;++i) {
        flat.step();
        defaults.step();
        raised.step();
        check(flat.pose.position.x==defaults.pose.position.x && flat.pose.position.z==defaults.pose.position.z &&
              flat.last_step.signed_distance==defaults.last_step.signed_distance,"Exact default trajectory");
        auto state = raised.fidelity_state();
        auto camera = raised.camera_pose();
        double traveled = std::hypot(raised.pose.position.x-origin["x"].get<double>(),
                                     raised.pose.position.z-origin["z"].get<double>());
        double expected = std::clamp(.30*std::min(traveled-.35*scale,1.15*scale-traveled),0.,.06*scale);
        close(state.lift,expected,"Body follows profile");
        close(camera.position.y,raised.configuration.camera_height+expected,"Camera follows body");
        close(camera.projection.pitch_down,raised.configuration.projection.pitch_down-state.pitch_up,"Camera pitch");
        close(state.applied_speed,raised.last_step.signed_distance*60,"Applied speed");
        if (state.lift>0) {
            if (!first) first = i;
            last = i;
            if (state.applied_speed < 2.2) slower = true;
        }
        peak = std::max(peak,state.lift);
        up = std::max(up,state.pitch_up);
        down = std::min(down,state.pitch_up);
        if (i==12 && scale==1.) {
            double delta = .037*12-.35;
            close(traveled,.35+delta/std::hypot(1.,.3),"Projected travel");
            close(state.pitch_up,std::atan2(.06,.46),"Uphill pitch");
            close(state.applied_speed,2.22/std::hypot(1.,.3),"Uphill speed");
        }
    }
    close(peak,.06*scale,"Peak height");
    check(up>.05 && down<-.05 && slower && last<int(raised.frame),"Complete rise and descent");
    check(raised.last_step.contact_limited && int(raised.frame)==contact_step,
          "Unexpected first contact after platform");
    close(raised.pose.position.x,flat.pose.position.x,"Same obstacle X");
    close(raised.pose.position.z,flat.pose.position.z,"Same obstacle Z");
    std::cout<<"Lift on frames "<<first<<"–"<<last<<", peak "<<peak<<", contact "<<raised.frame<<"\n";
}
}

int main(int argc, char** argv) {
    try {
        check(argc==3,"Expected default map path and asset directory");
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(argv[2]));
        auto renderer = sim::make_renderer("software",1);
        auto config = sim::read_json(argv[1]);
        configuration(config,assets);
        delay(config,assets,*renderer);
        textures(config,assets,*renderer);
        surface(config,assets,*renderer);
        swept_contact(config,assets);
        auto base = std::filesystem::path(argv[1]);
        // Full-throttle contact steps reported in docs/fidelity.md.
        auto check_map = [&](const std::filesystem::path& path, int step) {
            std::cout<<path.filename().string()<<" ";
            traversal(sim::read_json(path),assets,*renderer,step);
        };
        check_map(base,66);
        check_map(base.parent_path()/"showcase.json",58);
        check_map(base.parent_path()/"showcase-boxes.json",58);
        check_map(base.parent_path()/"room-run6.json",26);
        check_map(base.parent_path()/"switchyard.json",95);
        check_map(base.parent_path()/"studio.json",114);
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<"\n";
        return 1;
    }
}
