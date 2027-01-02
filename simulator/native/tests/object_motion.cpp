#include "lab/survey.hpp"
#include "lab/tape.hpp"
#include "scene/asset_loader.hpp"
#include "server/observer.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace sim;
using Catalog = std::shared_ptr<const AssetCatalog>;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void close(double actual, double expected, const char* message, double tolerance = 1e-9) {
    if (std::abs(actual-expected) < tolerance) return;
    throw std::runtime_error(std::string(message)+" "+std::to_string(actual)+" vs "+std::to_string(expected));
}
template<class F> void reject(F call) {
    try { call(); } catch (const std::exception&) { return; }
    throw std::runtime_error("Invalid motion accepted");
}

Catalog fixtures(const char* directory) {
    auto assets = std::make_shared<AssetCatalog>(load_asset_catalog(directory));
    auto add = [&](const char* name, double width, double depth, double bottom = 0) {
        auto asset = std::make_shared<Asset>();
        asset->solids.push_back({{{0,0},0},{width,depth},bottom,bottom+.12});
        assets->objects[name] = asset;
        return asset;
    };
    add("block",.2,.18);
    add("foil",.001,1);
    add("blade",.002,.2);
    add("high",.001,1,.121);
    add("low",.001,1,.119);
    add("turn",.01,.01);
    add("ceiling",4,4,2);
    add("empty",.1,.1)->solids.clear();
    add("complex",.1,.1)->solids.resize(33);
    add("double",.2,.18)->solids.push_back({{{.05,.35},0},{.1,.1},0,.12});
    return assets;
}

Json instance(const char* asset, double x, double z = 0, double angle = 0) {
    return {{"id",asset},{"asset",asset},{"x",x},{"z",z},{"rotationRadians",angle}};
}
Json rig(Json cfg, bool rc = false, const char* asset = "block", double x = .8,
         double z = 0, double angle = 0) {
    auto prop = instance(asset,x,z,angle);
    prop["motion"] = {{"massKg",.25},{"friction",.4}};
    cfg["map"] = {{"columns",4},{"rows",4},{"instances",Json::array({prop})}};
    cfg["vehicle"]["radius"] = .26;
    cfg["vehicle"]["speedUnitsPerFrame"] = .04;
    cfg["fps"] = 50;
    cfg["fidelity"] = {{"driveModel",rc ? "rc" : "ideal"},{"objectMotion",true}};
    cfg["spawn"] = {{"x",0},{"z",0},{"headingRadians",0}};
    return cfg;
}
Vec prop(const World& w) { return w.configuration.map->objects.at(0).pose.position; }
void drive(World& w, int ticks, double duty = 1) {
    w.input = {duty>0,duty<0,0,std::abs(duty)};
    for (int i=0;i<ticks;++i) w.step();
}
World collide(const Json& cfg, const Catalog& assets, double duty = 1) {
    World w(cfg,assets);
    auto before = w.configuration.map;
    for (int i=0;i<180;++i) {
        drive(w,1,duty);
        if (w.last_step.contact_limited) {
            validate_vehicle_pose(w.pose,w.configuration.vehicle,*w.configuration.map);
            return w;
        }
        check(w.configuration.map==before,"Moved before impact");
    }
    throw std::runtime_error("Missing impact");
}

void response(const Json& config, const Catalog& assets) {
    for (bool rc : {false,true}) {
        auto cfg = rig(config,rc);
        auto hit = collide(cfg,assets);
        close(hit.pose.position.x,.465,"Car crossed original contact");
        double shift = prop(hit).x-.8;
        close(shift,rc ? .017954701642595 : .026648538409245,"Normal impact");
        close(prop(hit).z,0,"Unforced lateral motion");
        check(hit.object_motion().revision==1 && hit.revision==0 && hit.configuration.document==cfg,
              "Displacement changed settings");

        auto slow = collide(cfg,assets,.5);
        check(prop(slow).x>.8 && prop(slow).x<prop(hit).x,"Impact strength");
        for (int fps : {30,60,120}) {
            auto rate = cfg;
            rate["fps"] = fps;
            rate["vehicle"]["speedUnitsPerFrame"] = 2./fps;
            close(prop(collide(rate,assets)).x,.8+shift,"Rate dependence");
        }
        auto rear = collide(rig(config,rc,"block",-.8),assets,-1);
        close(prop(rear).x,-.8-(rc ? .009806643589018 : shift),"Reverse impact");

        auto& profile = cfg["map"]["instances"][0]["motion"];
        profile["massKg"] = 3;
        auto heavy = collide(cfg,assets);
        check(prop(heavy).x>.8 && prop(heavy).x<prop(slow).x,"Heavy case");
        if (!rc) close(prop(heavy).x,.803720774832375,"Heavy slide");
        profile = {{"massKg",.25},{"friction",.8}};
        auto rough = collide(cfg,assets);
        check(prop(rough).x>.8 && prop(rough).x<prop(hit).x,"Higher friction");

        auto scene = hit.configuration.map;
        drive(hit,100);
        close(hit.pose.position.x,.465+shift,"Subsequent stop");
        drive(hit,6,0);
        drive(hit,25);
        check(hit.last_step.contact_limited && hit.configuration.map==scene &&
              hit.object_motion().revision==1,"Pumped by repeated pressure");
        drive(hit,40,-1);
        check(hit.pose.position.x<.3 && !hit.object_motion().objects.at(0).latched,"Reverse release");
        drive(hit,140);
        check(prop(hit).x>.8+shift && hit.object_motion().revision==2,"No second impact");
    }
}

void incidence(const Json& config, const Catalog& assets) {
    // Real ball radius .0585. At this lateral offset the common normal
    // against the rounded bumper is (.8,.6), giving 1.6 U/s normal speed.
    auto ball = collide(rig(config,false,"studio-ball",.8,.1915),assets);
    close(ball.pose.position.x,.525,"Ball contact point");
    close(prop(ball).x,.81550316700139,"Glancing x");
    close(prop(ball).z,.20312737525104,"Glancing z");
    double offset = .034/std::sqrt(2.);
    auto corner = collide(rig(config,false,"block",.801+offset,.226+offset),assets);
    close(corner.pose.position.x,.5,"Vertex impact");
    close(prop(corner).x-.801-offset,.011304480351759,"Vertex x");
    close(prop(corner).z-.226-offset,.011304480351759,"Vertex z");
    auto tilted = collide(rig(config,false,"foil",.8,0,pi/6),assets);
    close(prop(tilted).x,.81888108777995,"Slanted face x");
    close(prop(tilted).z,-.01090100111235,"Slanted face z");

    // The rear corner swings into the object even as the center moves away.
    auto turn = rig(config,false,"turn",-.18,-.178);
    turn["vehicle"]["speedUnitsPerFrame"] = .15;
    World swing(turn,assets);
    swing.input = {true,false,-1,1};
    swing.step();
    close(swing.last_step.travel_fraction,.0980383083166,"Transient strike");
    close(prop(swing).x,-.18,"Transient strike normal");
    close(prop(swing).z,-.195718984022355,"Rotational impulse");

    for (bool rc : {false,true}) {
        World pass(rig(config,rc,"studio-ball",.8,.2285),assets);
        auto scene = pass.configuration.map;
        drive(pass,rc ? 48 : 31);
        check(pass.pose.position.x>1.1 && pass.configuration.map==scene,"Tangent moved ball");
        World flush(rig(config,rc,"block",.335),assets);
        drive(flush,15);
        check(flush.last_step.contact_limited && !flush.object_motion().revision,"Impulse from rest");
    }
}

void confinement(const Json& config, const Catalog& assets) {
    // Legacy box footprints need finite headroom below a room ceiling,
    // including imported mesh props.
    for (auto asset : {"printed-carton","daypack","slumped-backpack","tool-case"}) {
        auto cfg = rig(config,false,asset);
        cfg["map"]["instances"].push_back(instance("ceiling",0));
        close(prop(collide(cfg,assets)).x,.826648538409245,"Pinned by ceiling");
    }
    for (bool rc : {false,true}) {
        auto encounter = [&](Json other, const char* asset = "block") {
            auto cfg = rig(config,rc,asset);
            cfg["map"]["instances"].push_back(other);
            return collide(cfg,assets);
        };
        // A .002 U piece could cross this .001 U stop in a single slide
        // and have clear endpoints. Clip at the intervening contact.
        close(prop(encounter(instance("foil",.8055),"blade")).x,.804,"Thin stop");
        auto wall = encounter(instance("foil",.9075));
        close(prop(wall).x,.807,"Wall stop");
        auto invalid = wall.object_state();
        invalid["objects"][0]["x"] = .81;
        reject([&]{wall.set_display_objects(invalid);});
        close(prop(wall).x,.807,"Restored overlapping blocker");
        close(prop(encounter(instance("foil",.9005))).x,.8,"Trapped prop");
        close(prop(encounter(instance("foil",.958538874496256,0,pi/6))).x,.806,"Rotated stop");
        close(prop(encounter(instance("low",.9075))).x,.807,"Blocked underside");
        check(prop(encounter(instance("high",.9075))).x>.81,"Clear underside");
        close(prop(encounter(instance("turn",.912,.35),"double")).x,.807,"Offset part");
        auto tied = rig(config,rc,"block",.8,.1);
        tied["map"]["instances"].push_back(instance("block",.8,-.1));
        tied["map"]["instances"][1]["id"] = "anchored";
        close(prop(collide(tied,assets)).x,.8,"Simultaneous fixed contact");
        auto neighbor = instance("block",1.008);
        neighbor["id"] = "neighbor";
        neighbor["motion"] = {{"massKg",.25},{"friction",.4}};
        auto pair = encounter(neighbor);
        close(prop(pair).x,.808,"Prop against prop");
        close(pair.configuration.map->objects[1].pose.position.x,1.008,"Impulse cascade");
        auto edge = collide(rig(config,rc,"block",1.895),assets);
        close(prop(edge).x,1.9,"Map perimeter");
        auto pad = rig(config,rc,"blade",.339);
        pad["map"]["columns"] = pad["map"]["rows"] = 8;
        pad["fidelity"]["raisedFloor"] = true;
        auto stopped = collide(pad,assets);
        check(prop(stopped).x>.339 && prop(stopped).x<=.349+1e-10,"Prop entered pad");
    }
}

void history(const Json& config, const Catalog& assets) {
    for (bool rc : {false,true}) {
        auto cfg = rig(config,rc);
        World original(cfg,assets);
        auto copy = original;
        lab::Tape run(cfg);
        for (int i=0;i<70;++i) {
            drive(copy,1);
            run.append(copy);
        }
        check(copy.configuration.map!=original.configuration.map && prop(original).x==.8,
              "Changed a retained scene");
        auto report = lab::replay(run,assets,{{"objectMotion",false}});
        check(report.at("verified")==true && report.at("baseline").at("objectMotion")==copy.object_state() &&
              !report.at("counterfactual").contains("objectMotion") && report.at("separation").at("max")>0,
              "Replay missed motion or fixed comparison");
        auto fresh = original;
        drive(fresh,70);
        check(fresh.object_state()==copy.object_state(),"Replay missed prop state");
        auto first = copy.object_state();
        auto moved = prop(copy).x;

        auto view = original;
        view.frame = copy.frame;
        view.pose = copy.pose;
        view.set_display_objects(first);
        auto scene = view.configuration.map;
        view.set_display_objects(first);
        check(view.configuration.map==scene && prop(view).x==moved &&
              view.object_state()==copy.native_state().at("objectMotion"),"Observer scene");
        auto invalid = [&](Json value) {
            reject([&]{view.set_display_objects(value);});
            check(view.configuration.map==scene && view.object_state()==first,"Invalid observer changed scene");
        };
        auto bad = first;
        bad["objects"][0]["x"] = .8; // now occupied by the car
        invalid(bad);
        bad["objects"][0]["x"] = .99;
        invalid(bad);
        bad = first;
        bad["objects"][0]["index"] = 1u;
        invalid(bad);
        bad = first;
        bad["objects"][0]["latched"] = 1;
        invalid(bad);
        bad = first;
        bad["revision"] = copy.frame+1;
        invalid(bad);

        copy.configure({{"camera",{{"height",.17}}},{"fps",60}});
        copy.step();
        check(copy.revision==1 && copy.object_state()==first && prop(copy).x==moved,"Configuration lost prop");
        copy.playing = false;
        copy.configure({{"fidelity",{{"objectMotion",false}}}});
        drive(copy,10);
        check(prop(copy).x==moved && copy.object_state()==first,"Disabling changed positions");
        copy.playing = true;
        copy.configure({{"fps",30}});
        copy.start_tour();
        copy.step();
        check(prop(copy).x==.8 && !copy.object_motion().revision,"Fresh tour or pending patch kept props");
        command(fresh,"reset",Json::object());
        check(fresh.frame==0 && prop(fresh).x==.8 && !fresh.object_motion().revision,"Reset kept prop");
    }
}

void observations(const Json& config, const Catalog& assets) {
    auto cfg = rig(config,false,"printed-carton");
    World host(cfg,assets);
    auto view = observer_world(observer_update(host,Json::object()),nullptr,assets);
    auto before = view.configuration.map;
    lab::Tape run(cfg);
    for (int i=0; i<30 && !host.object_motion().revision; ++i) {
        drive(host,1);
        if (!host.object_motion().revision) run.append(host);
    }
    check(host.object_motion().revision==1,"No carton displacement");
    auto update = [&] {
        Json request = {{"epoch",view.epoch},{"revision",view.revision}};
        return Json::parse(observer_update(host,request).dump());
    };
    auto shifted = update();
    check(!shifted.contains("settings"),"Motion invalidated configuration");
    auto bad = shifted;
    bad.erase("objectMotion");
    reject([&]{observer_world(bad,&view,assets);});
    view = observer_world(shifted,&view,assets);
    check(view.configuration.map!=before && view.object_state()==host.object_state(),"Missed observer impact");
    bad = shifted;
    bad["objectMotion"]["objects"][0]["x"] = prop(host).x+.001;
    reject([&]{observer_world(bad,&view,assets);});

    auto other = host;
    other.set_display_objects(bad.at("objectMotion"));
    auto altered = run;
    run.append(host);
    altered.append(other);
    check(run.evaluator()!=altered.evaluator(),"Tape ignored object position");

    // Compare the exact impact tick. Only the carton should change in the
    // camera. Reuse one renderer to exercise geometry and lighting caches.
    cfg["fidelity"]["objectMotion"] = false;
    World fixed(cfg,assets);
    drive(fixed,static_cast<int>(host.frame));
    close(fixed.pose.position.x,host.pose.position.x,"Impact pose");
    auto renderer = make_renderer("software",1);
    for (Rendering mode : {Rendering::standard,Rendering::picar_v1,Rendering::picar}) {
        const ImageRequest request{160,120,.8,Device::native,mode};
        auto old = capture(fixed,*renderer,request).at("sensor");
        auto sensor = capture(host,*renderer,request).at("sensor");
        check(sensor.size()==1 && sensor.at("image").size()==5 && sensor!=old,"Invisible impact or extra sensor fields");
        check(sensor==stream_frame(host,*renderer,request,"camera",0).at("sensor") &&
              sensor==capture(view,*renderer,request).at("sensor"),"Displaced scene or exposure mismatch");
    }
    auto moved = view.configuration.map;
    drive(host,6,-1);
    view = observer_world(update(),&view,assets);
    check(view.configuration.map==moved && view.object_state()==host.object_state() &&
          !view.object_motion().objects.front().latched,"Observer missed release");
    host.playing = false;
    host.configure({{"fidelity",{{"objectMotion",false}}}});
    view = observer_world(update(),&view,assets);
    close(prop(view).x,prop(host).x,"Observer lost position after disabling motion");

    // A displacement crosses a cell boundary. A later scan facing away
    // cannot reveal it, but seeing through the old location clears that cell.
    cfg = rig(config,false,"block",.84);
    World starting(cfg,assets);
    auto hit = collide(cfg,assets);
    lab::Survey map;
    using Cell = lab::Survey::Cell;
    Vec old{.74,.001}, current{.76,.001};
    auto scan = [&](const World& w, double sign) {
        map.observe(*w.configuration.map,{{0,0},{sign,0}},{0,.16},true);
    };
    scan(starting,1);
    check(map.cell(old)==Cell::hit,"Missing first survey hit");
    scan(hit,-1);
    check(map.cell(old)==Cell::hit,"Revealed unobserved motion");
    scan(hit,1);
    check(map.cell(old)==Cell::free && map.cell(current)==Cell::hit,"Stale survey obstacle");
    auto revision = map.revision();
    scan(hit,1);
    check(map.revision()==revision,"Identical scan invalidated grid");
}

void settings(const Json& config, const Catalog& assets) {
    auto cfg = rig(config);
    auto& profile = cfg["map"]["instances"][0]["motion"];
    for (const Json& value : std::vector<Json>{nullptr,Json::array(),true,{{"massKg",.1}},
             {{"massKg",0},{"friction",.4}},{{"massKg",51},{"friction",.4}},
             {{"massKg",.1},{"friction",0}},{{"massKg",.1},{"friction",2}},
             {{"massKg",true},{"friction",.4}},{{"massKg",.1},{"friction",.4},{"extra",1}},
             {{"massKg",.1},{"friction",std::numeric_limits<double>::infinity()}}}) {
        profile = value;
        reject([&]{World bad(cfg,assets);});
    }
    reject([&]{World bad(rig(config,false,"empty"),assets);});
    reject([&]{World bad(rig(config,false,"complex"),assets);});
    auto excessive = rig(config);
    auto& instances = excessive["map"]["instances"];
    auto prop_copy = instances[0];
    for (int i=0;i<32;++i) instances.push_back(prop_copy);
    reject([&]{World bad(excessive,assets);});
    cfg = rig(config);
    cfg["fidelity"].erase("objectMotion");
    World legacy(cfg,assets);
    reject([&]{legacy.configure({{"fidelity",{{"objectMotion",1}}}});});
    check(!legacy.configuration.fidelity.object_motion && !legacy.native_state().contains("objectMotion"),
          "Historical default changed");
    cfg["fidelity"]["objectMotion"] = true;
    cfg["map"]["instances"][0].erase("motion");
    World fixed(cfg,assets);
    auto old = legacy.configuration.map, scene = fixed.configuration.map;
    drive(legacy,80);
    drive(fixed,80);
    check(legacy.configuration.map==old && fixed.configuration.map==scene &&
          legacy.pose.position.x==fixed.pose.position.x && fixed.last_step.contact_limited,
          "Disabled or anchored response");
    close(prop(fixed).x,.8,"Fixed position");
}
}

int main(int argc, char** argv) {
    try {
        check(argc==3,"Expected default map and asset directory");
        auto config = sim::read_json(argv[1]);
        auto assets = fixtures(argv[2]);
        settings(config,assets);
        response(config,assets);
        incidence(config,assets);
        confinement(config,assets);
        history(config,assets);
        observations(config,assets);
        return 0;
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
