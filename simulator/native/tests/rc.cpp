#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace sim;
using Catalog = std::shared_ptr<const AssetCatalog>;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
void close(double a, double b, const std::string& message, double tolerance = 1e-10) {
    check(std::abs(a-b)<tolerance,message+": "+std::to_string(a)+" vs "+std::to_string(b));
}
void steps(World& w, int n) {
    for (int i=0;i<n;++i) w.step();
}
void drive(World& w, double throttle, double steering = 0) {
    w.input = {throttle>0,throttle<0,steering,std::abs(throttle)};
}
double duty(const World& w) {
    auto a = w.applied_input();
    check(a.throttle>=0 && a.throttle<=1 && std::abs(a.steering)<=1 &&
          int(a.forward)+int(a.reverse)==int(a.throttle>0),"Canonical applied controls");
    return (int(a.forward)-int(a.reverse))*a.throttle;
}

Json track(Json config) {
    config["map"] = {{"columns",100},{"rows",100},{"obstacles",Json::array()}};
    config["spawn"] = {{"x",0},{"z",0},{"headingRadians",0}};
    config["fps"] = 100;
    config["fidelity"] = {{"driveModel","rc"},{"rc",{
        {"fullSpeed",2},{"acceleration",4},{"reverseRatio",.5},{"deadband",.1},
        {"drag",1},{"coastDeceleration",.5},{"brakeDeceleration",6},{"reverseDelaySeconds",.12},
        {"servoRate",2},{"servoTimeSeconds",.1},{"lateralAcceleration",1}}}};
    return config;
}

void configuration(Json config, const Catalog& assets) {
    World w(config,assets);
    check(w.configuration.fidelity.drive_model=="ideal","Default model");
    close(w.configuration.fidelity.rc.full_speed,2.22,"Default full speed");
    w.configure({{"fidelity",{{"driveModel","rc"},{"rc",{{"fullSpeed",3.1}}}}}});
    w.configure({{"fidelity",{{"rc",{{"servoRate",4}}}}}});
    const auto pending = w.native_state();
    for (const Json& settings : std::vector<Json>{
        {{"driveModel",nullptr}},{{"driveModel","RC"}},{{"driveModel",true}},
        {{"rc",nullptr}},{{"rc",Json::array()}},{{"rc",{{"typo",nullptr}}}},
        {{"rc",{{"fullSpeed",.005}}}},{{"rc",{{"fullSpeed",26}}}},{{"rc",{{"reverseRatio",1.2}}}},
        {{"rc",{{"servoTimeSeconds",-1}}}},{{"rc",{{"servoRate",0}}}},{{"rc",{{"acceleration",0}}}},
        {{"rc",{{"drag",-1}}}},{{"rc",{{"deadband",1}}}},{{"rc",{{"reverseDelaySeconds",6}}}},
        {{"rc",{{"brakeDeceleration",false}}}},{{"rc",{{"coastDeceleration","1"}}}},
        {{"rc",{{"lateralAcceleration",nullptr}}}},
        {{"rc",{{"lateralAcceleration",std::numeric_limits<double>::infinity()}}}},
        {{"rc",{{"drag",std::numeric_limits<double>::quiet_NaN()}}}}}) {
        bool rejected = false;
        try { w.configure({{"fidelity",settings}}); } catch (const std::invalid_argument&) { rejected = true; }
        check(rejected && w.native_state()==pending,"Invalid patch changed pending settings");
        config["fidelity"] = settings;
        rejected = false;
        try { World bad(config,assets); } catch (const std::invalid_argument&) { rejected = true; }
        check(rejected,"Invalid document accepted");
    }
    check(w.configuration.fidelity.drive_model=="ideal" && w.revision==0,"Deferred model switch");
    w.step();
    check(w.configuration.fidelity.drive_model=="rc" && w.revision==1,"RC active");
    close(w.configuration.fidelity.rc.full_speed,3.1,"Merged full speed");
    close(w.configuration.fidelity.rc.servo_rate,4,"Merged servo tuning");
}

void ideal(Json config, const Catalog& assets) {
    World original(config,assets);
    config["fidelity"] = {{"driveModel","ideal"},{"rc",{{"fullSpeed",0}}}};
    World explicit_ideal(config,assets);
    auto renderer = make_renderer("software",1);
    for (int i=0;i<80;++i) {
        double command = i<30 ? .7 : i<40 ? 0 : -.5;
        for (auto* w : {&original,&explicit_ideal}) {
            drive(*w,command,.4);
            w->step();
            close(duty(*w),command,"Ideal drive");
            close(w->applied_input().steering,.4,"Ideal steering");
        }
        check(original.pose.position.x==explicit_ideal.pose.position.x &&
              original.pose.position.z==explicit_ideal.pose.position.z &&
              original.pose.direction.x==explicit_ideal.pose.direction.x &&
              original.pose.direction.z==explicit_ideal.pose.direction.z,"Exact ideal pose");
    }
    check(render_rgb(original,*renderer,160,120)==render_rgb(explicit_ideal,*renderer,160,120),"Ideal RGB");
    check(!original.native_state().contains("fidelity") &&
          explicit_ideal.native_state().at("fidelity").size()==4,"No RC diagnostics for ideal");
    original.configure({{"fps",20},{"fidelity",{{"startupLagMs",75}}}});
    drive(original,.8,.3);
    original.step();
    close(duty(original),0,"Ideal waiting");
    close(original.applied_input().steering,.3,"Ideal idle servo");
    original.step();
    close(duty(original),.4,"Ideal fractional startup");
}

void longitudinal(Json config, const Catalog& assets) {
    World w(config,assets);
    drive(w,.1);
    steps(w,100);
    close(w.pose.position.x,0,"Deadband");
    close(duty(w),0,"Deadband command");
    drive(w,1);
    steps(w,50);
    double v = 2*(1-std::exp(-1.));
    close(w.fidelity_state().motor_speed,v,"Motor speed at 0.5 s");
    close(w.pose.position.x,1-v/2,"Integrated travel at 0.5 s");
    auto coast = w;
    drive(coast,0);
    steps(coast,200);
    close(coast.fidelity_state().motor_speed,0,"Neutral reaches rest");
    double coast_length = coast.pose.position.x-w.pose.position.x;
    close(coast_length,v-.5*std::log1p(v/.5),"Integrated coast to rest");
    auto rolling = w;
    rolling.configure({{"fidelity",{{"rc",{{"drag",0}}}}}});
    drive(rolling,.05);
    steps(rolling,300);
    close(rolling.pose.position.x-w.pose.position.x,v*v,"Constant rolling resistance");
    drive(w,.55);
    steps(w,1000);
    close(duty(w),.5,"Remapped throttle");
    close(w.fidelity_state().motor_speed,1,"Half-speed target",1e-8);
    std::cout<<"At 0.5 s motor speed "<<v<<", coast distance "<<coast_length<<"\n";
}

void reversal(Json config, const Catalog& assets) {
    config["fidelity"]["startupLagMs"] = 50;
    World w(config,assets);
    drive(w,1);
    steps(w,55);
    double start = w.pose.position.x, v = w.fidelity_state().motor_speed;
    double brake_time = std::log1p(v/6.5), stop = start+v-6.5*brake_time;
    drive(w,-1);
    auto slow = w;
    slow.configure({{"fps",1}});
    slow.step();
    w.step();
    check(w.native_state().at("fidelity").at("braking") && w.last_step.signed_distance>0,"Brake before reversing");
    close(duty(w),0,"Brake cuts drive");
    steps(w,19);
    close(w.pose.position.x,stop,"Brake distance");
    close(w.fidelity_state().motor_speed,0,"Interlocked at rest");
    close(w.native_state().at("fidelity").at("reverseDelayRemainingSeconds"),.12+brake_time-.2,"Reverse wait");
    auto edited = w;
    edited.configure({{"fidelity",{{"rc",{{"reverseDelaySeconds",.3}}}}}});
    edited.step();
    close(edited.native_state().at("fidelity").at("reverseDelayRemainingSeconds"),.3+brake_time-.21,
          "Interlock edit credits elapsed time");
    auto cancelled = w;
    drive(cancelled,0);
    steps(cancelled,100);
    close(cancelled.pose.position.x,stop,"Neutral cancels reversal");
    steps(w,14);
    close(w.pose.position.x,stop,"Interlock followed by startup lag");
    w.step();
    close(duty(w),-(.35-brake_time-.12-.05)/.01,"Partial reverse tick");
    steps(w,65);
    double active = 1-brake_time-.12-.05;
    double reverse_speed = -(1-std::exp(-2*active));
    close(w.fidelity_state().motor_speed,reverse_speed,"Reverse motor");
    close(w.pose.position.x,stop-active-reverse_speed/2,"Reverse travel");
    close(w.pose.position.x,slow.pose.position.x,"All reversal phases within 1 Hz tick");
    close(duty(slow),-active,"Mean signed duty across braking, delays and drive");
    std::cout<<"Opposing command stopped in "<<brake_time<<" s over "<<stop-start<<" units\n";
}

void turning(Json config, const Catalog& assets) {
    World w(config,assets);
    drive(w,0,1);
    steps(w,10);
    close(w.applied_input().steering,.2,"Rate-limited servo");
    steps(w,40);
    close(w.applied_input().steering,1-.2*std::exp(-1.),"First order settling");
    close(w.pose.direction.x,1,"Steering alone cannot turn");
    w.configure({{"fidelity",{{"rc",{{"servoTimeSeconds",0}}}}}});
    drive(w,0,-1);
    steps(w,100);
    close(w.applied_input().steering,-1,"Slew only");
    drive(w,-.2,-1);
    steps(w,50);
    check(w.last_step.yaw_delta<0 && w.pose.direction.z<0,"Reverse steering at crawl speed");

    auto arc = [&](int fps) {
        config["fps"] = fps;
        World path(config,assets);
        drive(path,1,1);
        steps(path,2*fps);
        return path;
    };
    auto reference = arc(1000);
    check(reference.native_state().at("fidelity").at("tractionLimited").get<bool>(),"Lateral limit");
    double speed = reference.fidelity_state().applied_speed;
    close(-reference.last_step.yaw_delta*1000*speed,1,"Lateral acceleration cap");
    for (int i=0;i<100;++i) {
        steps(w,100);
        close(std::hypot(w.pose.direction.x,w.pose.direction.z),1,"Long turn unit heading",1e-15);
    }
    double max_gap = 0;
    for (int fps : {1,20,30,60,90,120,240}) {
        World path = arc(fps);
        close(path.fidelity_state().motor_speed,reference.fidelity_state().motor_speed,"FPS independent speed");
        double gap = std::hypot(path.pose.position.x-reference.pose.position.x,
                                path.pose.position.z-reference.pose.position.z);
        max_gap = std::max(max_gap,gap);
        check(gap<.0001 && path.pose.direction.z<0,"Left turn over two seconds");
        close(std::hypot(path.pose.direction.x,path.pose.direction.z),1,"Unit heading");
    }
    std::cout<<"Maximum two-second turn gap from 1000 Hz "<<max_gap<<" units\n";
}

void floor_and_contact(Json config, const Catalog& assets) {
    World flat(config,assets);
    config["fidelity"]["raisedFloor"] = true;
    World ramp(config,assets);
    drive(flat,1);
    drive(ramp,1);
    double peak = 0;
    bool slowed = false;
    for (int i=0;i<150;++i) {
        flat.step();
        ramp.step();
        auto f = ramp.fidelity_state();
        peak = std::max(peak,f.lift);
        close(ramp.camera_pose().position.y,ramp.configuration.camera_height+f.lift,"Camera follows ramp");
        close(f.motor_speed,flat.fidelity_state().motor_speed,"Surface speed");
        if (f.lift>0 && f.applied_speed<flat.fidelity_state().applied_speed-.01) slowed = true;
    }
    close(peak,.06,"Ramp height");
    check(slowed,"Climb projects to shorter horizontal travel");
    close(flat.pose.position.x-ramp.pose.position.x,2*(std::hypot(.2,.06)-.2),"Two slopes");

    config["map"]["obstacles"] = {{{"id","panel"},{"x",1.5},{"z",0},{"rotationRadians",.23},
        {"width",.002},{"depth",4},{"height",1},{"boundary",false}}};
    config["fps"] = 1;
    config["fidelity"]["rc"].update({{"fullSpeed",18},{"acceleration",90}});
    World wall(config,assets);
    drive(wall,1);
    wall.step();
    check(wall.last_step.contact_limited && wall.last_step.travel_fraction<1 &&
          wall.pose.position.x<1.5,"Thin rotated panel stops fast sweep");
    close(wall.fidelity_state().motor_speed,0,"Contact dissipates speed");
    validate_vehicle_pose(wall.pose.position,wall.configuration.vehicle.radius,*wall.configuration.map);
    auto hit = wall.pose;
    drive(wall,1,.1);
    steps(wall,50);
    close(wall.pose.position.x,hit.position.x,"No creep");
    close(wall.pose.direction.z,hit.direction.z,"No rotation into contact");
    close(wall.fidelity_state().applied_speed,0,"No hidden travel");
    drive(wall,-1);
    wall.step();
    check(wall.pose.position.x<hit.position.x && wall.fidelity_state().motor_speed<0,"Reverse away from contact");
}

void switchyard(Json config, const Catalog& assets) {
    // Gate-east on the actual track. Keep the expected chassis dimensions
    // independent of the implementation and use the map's vehicle scale.
    constexpr double x = .92, z = 1.46, foot = .19;
    double radius = config.at("vehicle").at("radius");
    double width = .17*radius/.26, length = .235*radius/.26, corner = .034*radius/.26;
    auto spawn = [&](double dx, double dz, double heading = -pi/2) {
        config["spawn"] = {{"x",x+dx},{"z",z+dz},{"headingRadians",heading}};
        return World(config,assets);
    };
    auto validate = [&](const World& w) {
        validate_vehicle_pose(w.pose.position,radius,*w.configuration.map,w.pose.direction);
    };
    auto gap = [&](const World& w) { return circle_clearance(w.pose,radius,{x,z},2*foot); };
    auto beside = spawn(.40,0);
    close(gap(beside),.40-width-foot,"Displayed side clearance");
    validate_vehicle_pose(beside.pose.position,radius,*beside.configuration.map);
    beside.configure({{"fps",30}});
    bool rejected = false;
    try { beside.configure({{"vehicle",{{"radius",.34}}}}); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected,"Larger body overlaps post");
    rejected = false;
    try { spawn(.40,0,pi); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected,"Same position facing post overlaps at bumper");

    for (bool rc : {false,true}) {
        config["fidelity"] = {{"driveModel",rc ? "rc" : "ideal"}};
        for (double offset : {-.40,.40,width+foot}) {
            auto pass = spawn(offset,.8);
            drive(pass,1);
            for (int i=0;i<(rc ? 70 : 45);++i) {
                pass.step();
                check(!pass.last_step.contact_limited && pass.last_step.signed_distance>0 &&
                      pass.last_step.travel_fraction==1,"Clear side pass reported blocked motion");
                validate(pass);
            }
            check(pass.pose.position.z<z-.8,"Side pass did not clear gate");
        }
        for (double offset : {0.,.34}) {
            auto w = spawn(offset,.8);
            drive(w,1);
            for (int i=0;i<70 && !w.last_step.contact_limited;++i) w.step();
            double side = std::max(0.,offset-width+corner);
            double stop = z+length-corner+std::sqrt((foot+corner)*(foot+corner)-side*side);
            check(w.last_step.contact_limited && w.last_step.travel_fraction<1,"Missed round post");
            close(w.pose.position.z,stop,"Bumper or glancing corner contact");
            close(gap(w),0,"Displayed clearance at contact");
            validate(w);
            w.configure({{"fps",60}});
            for (int i=0;i<16;++i) {
                w.step();
                check(w.last_step.contact_limited && w.last_step.intended_distance>0 &&
                      w.last_step.travel_fraction==0 && duty(w)>0,"Blocked drive lost contact");
                close(w.pose.position.z,stop,"Blocked drive crept forward");
                close(w.fidelity_state().motor_speed,0,"Motor still moving against post");
            }
            drive(w,-1);
            if (rc) {
                steps(w,7);
                close(w.pose.position.z,stop,"RC reverse interlock skipped");
            }
            w.step();
            check(!w.last_step.contact_limited && w.last_step.signed_distance<0 &&
                  w.pose.position.z>stop,"Could not reverse away");
        }

        // The front swings into the post within .001 U of launch. A clipped
        // turn must retain that small yaw, including on a restored pose.
        auto turn = spawn(-width-foot-.00015,.18);
        drive(turn,0,-1);
        steps(turn,60);
        drive(turn,1,-1);
        turn.step();
        check(turn.last_step.contact_limited && turn.pose.direction.x>0 &&
              turn.last_step.signed_distance>0 && turn.last_step.signed_distance<.001,
              "Missed a short turning contact");
        validate(turn);
        turn.configure({{"fps",60}});
        drive(turn,-1,-1);
        if (rc) steps(turn,7);
        turn.step();
        check(!turn.last_step.contact_limited && turn.last_step.signed_distance<0,
              "Turning away from a post remained blocked");
        validate(turn);
    }

    // A diagonal through (.354,.354) relative to the post is inside the
    // old expanded square, but even a full-radius disc would clear it.
    config["fidelity"] = {{"driveModel","ideal"}};
    config["vehicle"]["speedUnitsPerFrame"] = 1.4;
    auto diagonal = spawn(-.2/std::sqrt(2.),1.2/std::sqrt(2.),-pi/4);
    drive(diagonal,1);
    diagonal.step();
    check(!diagonal.last_step.contact_limited,"Hit a phantom square corner");
    close(diagonal.last_step.signed_distance,1.4,"Clipped diagonal");

    // Both endpoint poses are clear and the center moves away. The rear
    // corner swings into the foot between them during this right turn.
    config["vehicle"]["speedUnitsPerFrame"] = .15;
    auto swing = spawn(.365,-.18);
    double angle = .15*std::tan(swing.configuration.vehicle.max_steering_angle)/.46;
    validate_vehicle_pose({x+.365+.15*std::sin(angle/2),z-.18-.15*std::cos(angle/2)},
                          radius,*swing.configuration.map,{std::sin(angle),-std::cos(angle)});
    drive(swing,1,-1);
    swing.step();
    check(swing.last_step.contact_limited,"Missed mid-turn corner strike");
    close(swing.last_step.travel_fraction,.19674484877592,"First turning contact",1e-9);
    validate(swing);
    auto clear = spawn(.370,-.18);
    drive(clear,1,-1);
    clear.step();
    check(!clear.last_step.contact_limited,"Square chassis corner blocked a clear turn");

    config["vehicle"]["speedUnitsPerFrame"] = 1.6;
    config["fps"] = 1;
    for (bool rc : {false,true}) {
        config["fidelity"] = {{"driveModel",rc ? "rc" : "ideal"},{"rc",{{"fullSpeed",8},{"acceleration",50}}}};
        auto fast = spawn(0,-.8);
        drive(fast,-1);
        fast.step();
        check(fast.last_step.contact_limited,"Tunneled through post in reverse");
        close(fast.pose.position.z,z-length-foot,"Fast reverse impact");
    }
}

void transitions(Json config, const Catalog& assets) {
    config["fidelity"]["startupLagMs"] = 100;
    World w(config,assets);
    w.playing = false;
    command(w,"set-chaser-input",{{"motion","forward"},{"steering",.6}});
    command(w,"step",{{"frames",3}});
    auto before = w.native_state();
    auto renderer = make_renderer("software",1);
    auto observation = capture(w,*renderer,{160,120,.8});
    check(before==w.native_state() && observation.at("sensor").size()==1,"Passive capture");
    require_keys(observation.at("sensor").at("image"),{"contentType","rendererId","width","height","dataUrl"});
    close(w.input.throttle,1,"Unchanged request");
    close(duty(w),0,"Delayed input");
    close(w.applied_input().steering,.06,"Servo runs during startup");
    close(w.fidelity_state().lag_remaining_ms,70,"Paused stepping");
    auto copy = w;
    copy.set_display_motion(-.6,{false,true,-.75,.35},32,-.8);
    close(copy.fidelity_state().lag_remaining_ms,32,"Display delay in milliseconds");
    close(copy.fidelity_state().motor_speed,-.8,"Display motor speed");
    close(copy.fidelity_state().applied_speed,-.6,"Display speed");
    close(duty(copy),-.35,"Display input");
    close(w.fidelity_state().applied_speed,0,"Independent copy");
    steps(copy,15);
    steps(w,15);
    check(w.native_state()==copy.native_state(),"Display does not actuate");
    double velocity = w.fidelity_state().motor_speed;
    w.configure({{"fps",50},{"fidelity",{{"rc",{{"fullSpeed",3}}}}}});
    close(w.fidelity_state().motor_speed,velocity,"Live tuning preserves motor state");
    w.step();
    close(w.fidelity_state().motor_speed,3+(velocity-3)*std::exp(-4*.02/3),"Rate and tuning edit");
    w.configure({{"fidelity",{{"rc",{{"fullSpeed",0}}}}}});
    close(w.fidelity_state().motor_speed,0,"Cut power while paused");
    close(duty(w),0,"No stale drive after cutoff");
    steps(w,50);
    close(w.last_step.signed_distance,0,"Disabled propulsion");
    w.configure({{"fidelity",{{"rc",{{"fullSpeed",2}}}}}});
    w.step();
    w.configure({{"fidelity",{{"startupLagMs",25}}}});
    close(w.fidelity_state().lag_remaining_ms,5,"Delay edit keeps elapsed time");
    w.step();
    close(duty(w),.75,"Fractional engagement");
    w.configure({{"fidelity",{{"driveModel","ideal"}}}});
    close(duty(w),0,"Model change resets actuation");
    w.step();
    close(w.last_step.signed_distance,0,"Ideal starts from rest");
    w.configure({{"fidelity",{{"driveModel","rc"}}}});
    close(w.applied_input().steering,0,"Fresh servo");
    for (const auto* id : {"reset","load-map"}) {
        drive(w,1,.5);
        steps(w,50);
        auto epoch = w.epoch;
        command(w,id,config);
        check(w.epoch!=epoch && !w.input.forward && w.frame==0,"New epoch");
        close(w.fidelity_state().motor_speed,0,"Reset speed");
        close(w.fidelity_state().lag_remaining_ms,0,"Reset lag");
        close(duty(w),0,"Reset motor command");
        close(w.applied_input().steering,0,"Reset steering");
    }
    drive(w,1,-1);
    steps(w,20);
    w.start_tour();
    close(w.fidelity_state().motor_speed,0,"Fresh tour");
    close(w.applied_input().steering,0,"Fresh tour steering");
}
}

int main(int argc, char** argv) {
    try {
        check(argc==3,"Expected default map path and asset directory");
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(argv[2]));
        auto config = sim::read_json(argv[1]);
        configuration(config,assets);
        ideal(config,assets);
        auto road = track(config);
        longitudinal(road,assets);
        reversal(road,assets);
        turning(road,assets);
        floor_and_contact(road,assets);
        transitions(road,assets);
        switchyard(sim::read_json(std::filesystem::path(argv[1]).parent_path()/"switchyard.json"),assets);
        return 0;
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<"\n";
        return 1;
    }
}
