#include "scene/asset_loader.hpp"
#include "server/observer.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
void check(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

void test(World& host) {
    auto pull = [&](const World* previous) {
        Json request;
        if (previous) request = {{"epoch",previous->epoch},{"revision",previous->revision}};
        else request = Json::object();
        auto update = observer_update(host,request);
        check(update.at("classification") == "non-sensor" && !update.contains("sensor"),"classification");
        auto view = observer_world(Json::parse(update.dump()),previous,host.assets);
        check(view.identity() == host.identity() && view.revision == host.revision &&
              view.playing == host.playing && view.simulation_time == host.simulation_time &&
              view.applied_command_sequence == host.applied_command_sequence,"time");
        check(host.native_state().at("pose") == view.native_state().at("pose") &&
              host.configuration.document == view.configuration.document,"display state");
        auto a = host.fidelity_state(), b = view.fidelity_state();
        check(a.applied_speed == b.applied_speed && a.lift == b.lift && a.pitch_up == b.pitch_up &&
              a.lag_remaining_ms == b.lag_remaining_ms && a.motor_speed == b.motor_speed &&
              host.applied_input().steering == view.applied_input().steering &&
              host.applied_input().forward == view.applied_input().forward &&
              host.applied_input().reverse == view.applied_input().reverse &&
              host.applied_input().throttle == view.applied_input().throttle,"motion");
        return view;
    };
    bool rejected = false;
    try { observer_world(observer_update(host,Json::object()),nullptr,nullptr); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected,"Rebuilt observer scene without an asset catalog");
    host.playing = false;
    auto view = pull(nullptr);
    auto original = view.configuration.map;
    command(host,"configure",{{"fidelity",{{"driveModel","rc"},{"startupLagMs",130},{"raisedFloor",true}}}});
    view = pull(&view);
    check(original != view.configuration.map && view.revision == 1,"revision boundary");
    auto same_scene = view.configuration.map;
    command(host,"set-chaser-input",{{"motion","forward"},{"steering",.1}});
    for (int i=0;i<49;++i) {
        host.step();
        view = pull(&view);
        check(same_scene == view.configuration.map,"reloaded unchanged scene");
    }
    check(view.applied_command_sequence == 1 && view.fidelity_state().lift > 0,"moving cut");
    auto renderer = make_renderer("software");
    check(render_rgb(host,*renderer,160,120) == render_rgb(view,*renderer,160,120),"local front RGB differs");
    Json delta = observer_update(host,{{"epoch",view.epoch},{"revision",view.revision}});
    check(!delta.contains("settings") && delta.dump().size() < 1024,"display delta size");
    auto rejects = [&](Json update, const World* previous) {
        try { observer_world(update,previous,host.assets); }
        catch (const std::exception&) { return; }
        throw std::runtime_error("Invalid update accepted");
    };
    check(observer_world(delta,&view,nullptr).configuration.map == same_scene,
          "Observer delta unexpectedly required an asset catalog");
    rejects(delta,nullptr);
    delta["frameIdentity"]["frameIndex"] = 1u;
    rejects(delta,&view);
    delta["frameIdentity"]["frameIndex"] = view.frame;
    delta["pose"]["directionZ"] = 10;
    rejects(delta,&view);
    command(host,"reset",Json::object());
    auto reset = pull(&view);
    check(reset.frame == 0 && reset.epoch != view.epoch && reset.configuration.map != same_scene,"epoch");
}
}

int main(int, char** argv) {
    try {
        World world(read_json(argv[1]),std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2])));
        test(world);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
