#include "server/world.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim {
uint64_t monotonic_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::string new_epoch() {
    static std::atomic<uint64_t> sequence{0};
    return "native-" + std::to_string(monotonic_us()) + "-" + std::to_string(++sequence);
}

static RcSettings read_rc(const Json& tuning) {
    require_keys(tuning,{"fullSpeed","reverseRatio","acceleration","brakeDeceleration","coastDeceleration",
                         "drag","deadband","reverseDelaySeconds","servoRate","servoTimeSeconds","lateralAcceleration"});
    RcSettings rc;
    auto read = [&](const char* key, double& field, double low, double high) {
        if (tuning.contains(key)) field = number(tuning,key,low,high);
    };
    read("fullSpeed",rc.full_speed,0,25);
    if (rc.full_speed > 0 && rc.full_speed < .01)
        throw std::invalid_argument("fullSpeed must be zero or at least 0.01");
    read("reverseRatio",rc.reverse_ratio,.05,1);
    read("acceleration",rc.acceleration,.01,100);
    read("brakeDeceleration",rc.brake_deceleration,0,100);
    read("coastDeceleration",rc.coast_deceleration,.01,50);
    read("drag",rc.drag,0,20);
    read("deadband",rc.deadband,0,.9);
    read("reverseDelaySeconds",rc.reverse_delay_seconds,0,5);
    read("servoRate",rc.servo_rate,.01,100);
    read("servoTimeSeconds",rc.servo_time_seconds,0,2);
    read("lateralAcceleration",rc.lateral_acceleration,.01,100);
    return rc;
}

FidelitySettings read_fidelity(const Json& settings) {
    require_keys(settings,{"floorTexture","raisedFloor","startupLagMs","driveModel","rc","objectMotion"});
    FidelitySettings result;
    if (settings.contains("floorTexture")) {
        const auto& texture = settings.at("floorTexture");
        if (texture != "map" && texture != "plain" && texture != "wood" && texture != "carpet")
            throw std::invalid_argument("Invalid floorTexture");
        result.floor_texture = texture.get<std::string>();
    }
    if (settings.contains("raisedFloor")) {
        if (!settings.at("raisedFloor").is_boolean())
            throw std::invalid_argument("raisedFloor must be a boolean");
        result.raised_floor = settings.at("raisedFloor").get<bool>();
    }
    if (settings.contains("objectMotion")) {
        if (!settings.at("objectMotion").is_boolean())
            throw std::invalid_argument("objectMotion must be a boolean");
        result.object_motion = settings.at("objectMotion").get<bool>();
    }
    if (settings.contains("startupLagMs"))
        result.startup_lag_ms = number(settings,"startupLagMs",0,5000);
    if (settings.contains("driveModel")) {
        const auto& model = settings.at("driveModel");
        if (model != "ideal" && model != "rc") throw std::invalid_argument("Invalid driveModel");
        result.drive_model = model.get<std::string>();
    }
    if (settings.contains("rc")) result.rc = read_rc(settings.at("rc"));
    return result;
}

static Configuration load_configuration(const Json& c, const AssetCatalog& assets) {
    require_keys(c, {"scenarioId", "map", "spawn", "tour", "vehicle", "camera", "materials", "fps", "fidelity"});
    if (!c.at("scenarioId").is_string() || c.at("scenarioId").get<std::string>().empty())
        throw std::invalid_argument("scenarioId must be nonempty");
    double fps = number(c,"fps",1,1000);
    auto map = load_map(c.at("map"),assets);

    const auto& v = c.at("vehicle");
    require_keys(v,{"speedUnitsPerFrame","wheelbase","radius","maxSteeringAngleRadians"});
    VehicleSettings vehicle{number(v,"speedUnitsPerFrame",0,10),number(v,"wheelbase",.001,10),
                            number(v,"radius",.001,10),number(v,"maxSteeringAngleRadians",0,70*pi/180)};

    const auto& camera = c.at("camera");
    require_keys(camera,{"height","pitchDownRadians","verticalFovDegrees","near","far","barrelDistortion","vignette","fisheyeFovDegrees"});
    double height = number(camera,"height",.001,10);
    vehicle.camera_height = height;
    Projection projection{number(camera,"pitchDownRadians",-pi/2+.01,pi/2-.01),
                          number(camera,"verticalFovDegrees",10,150),number(camera,"near",.001,10),
                          number(camera,"far",camera.at("near").get<double>()+.001,2000),
                          number(camera,"barrelDistortion",0,.5)};
    if (camera.contains("fisheyeFovDegrees") && camera.at("fisheyeFovDegrees") != 0) {
        projection.fisheye_fov_degrees = number(camera,"fisheyeFovDegrees",40,170);
        projection.barrel_distortion = 0; // replaced, so no later resampling
    }
    CameraEffects effects{projection.barrel_distortion,number(camera,"vignette",0,1)};
    apply_legacy_materials(map,c.at("materials"));
    FidelitySettings fidelity;
    if (c.contains("fidelity")) fidelity = read_fidelity(c.at("fidelity"));
    if (fidelity.floor_texture != "map") {
        auto kind = fidelity.floor_texture == "wood" ? TextureKind::floorboards :
                    fidelity.floor_texture == "carpet" ? TextureKind::carpet : TextureKind::none;
        set_floor_texture(map,kind);
    }
    if (fidelity.raised_floor) {
        const auto& spawn = c.at("spawn");
        add_raised_floor(map,{number(spawn,"x",-1000,1000),number(spawn,"z",-1000,1000)},
                         number(spawn,"headingRadians",-2*pi,2*pi));
    }
    return {c,std::make_shared<const Map>(std::move(map)),vehicle,projection,
            std::make_shared<const CameraSampler>(effects),height,fps,std::move(fidelity)};
}

static VehiclePose read_start_pose(const Json& start, const Configuration& configuration, const Map& map) {
    Vec position{number(start,"x",-1000,1000),number(start,"z",-1000,1000)};
    double angle = number(start,"headingRadians",-2*pi,2*pi);
    VehiclePose pose{position,{std::cos(angle),std::sin(angle)}};
    validate_vehicle_pose(pose,configuration.vehicle,map);
    return pose;
}

static std::pair<VehiclePose,double> read_tour_start(const Json& start, const Configuration& configuration, const Map& map) {
    require_keys(start,{"x","z","headingRadians","steering"});
    return {read_start_pose(start,configuration,map),number(start,"steering",-1,1)};
}

static VehiclePose validate_start_poses(const Configuration& configuration) {
    const auto& document = configuration.document;
    const auto& spawn = document.at("spawn");
    require_keys(spawn,{"x","z","headingRadians"});
    if (document.contains("tour")) read_tour_start(document.at("tour"),configuration,*configuration.map);
    return read_start_pose(spawn,configuration,*configuration.map);
}

World::World(const Json& document, std::shared_ptr<const AssetCatalog> catalog)
    : epoch(new_epoch()), configuration(load_configuration(document,*catalog)),
      pose(validate_start_poses(configuration)), last_step{pose,0,0,0,1,false},
      assets(std::move(catalog)), objects_(initial_objects(*configuration.map)) {}

void World::start_tour(const Json& overrides) {
    const auto& document = configuration.document;
    auto start = document.value("tour",document.at("spawn"));
    if (!start.contains("steering")) start["steering"] = .57;
    start.update(overrides);
    auto initial = initial_objects(*configuration.map);
    auto scene = position_objects(configuration.map,initial);
    const auto [tour_pose,steering] = read_tour_start(start,configuration,*scene);
    if (pending_) {
        auto pending_scene = position_objects(pending_->map,initial);
        validate_vehicle_pose(tour_pose,pending_->vehicle,*pending_scene);
        pending_->map = std::move(pending_scene);
    }
    configuration.map = std::move(scene);
    objects_ = std::move(initial);
    pose = tour_pose;
    last_step = {pose,0,0,0,1,false};
    input = {true,false,steering,1};
    reset_drive();
}

void World::reset_drive() {
    display_.reset();
    rc_ = {};
    applied_ = {false,false,0,0};
    drive_direction_ = 0;
    lag_remaining_ms_ = applied_speed_ = 0;
}

double World::next_step_interval() const {
    return 1/(pending_ ? pending_->fps : configuration.fps);
}

void World::apply_configuration(Configuration next) {
    const auto& old = configuration.fidelity;
    const auto& updated = next.fidelity;
    if (old.drive_model != updated.drive_model) {
        reset_drive();
    } else if (updated.drive_model == "rc") {
        if (updated.rc.full_speed == 0) {
            // Cut power and cancel the interlock. Steering has its own servo.
            double servo = rc_.servo;
            reset_drive();
            rc_.servo = applied_.steering = servo;
        } else {
            // A patch preserves the time spent in an active wait. It cannot
            // re-arm a timer that has already elapsed.
            if (rc_.lag_remaining > 0)
                rc_.lag_remaining = std::max(0.,rc_.lag_remaining+(updated.startup_lag_ms-old.startup_lag_ms)/1000);
            if (rc_.reverse_remaining > 0)
                rc_.reverse_remaining = std::max(0.,rc_.reverse_remaining+
                    (updated.rc.reverse_delay_seconds-old.rc.reverse_delay_seconds));
        }
    } else if (next.vehicle.speed == 0) {
        drive_direction_ = 0;
        lag_remaining_ms_ = 0;
    } else if (lag_remaining_ms_ > 0) {
        double elapsed = configuration.fidelity.startup_lag_ms-lag_remaining_ms_;
        lag_remaining_ms_ = std::max(0.,next.fidelity.startup_lag_ms-elapsed);
    }
    configuration = std::move(next);
    pending_.reset();
    ++revision;
}

Input World::drive_input(double interval) {
    int direction = input.forward ? 1 : input.reverse ? -1 : 0;
    if (input.throttle == 0 || configuration.vehicle.speed == 0) direction = 0;
    if (direction != drive_direction_) {
        drive_direction_ = direction;
        lag_remaining_ms_ = direction ? configuration.fidelity.startup_lag_ms : 0;
    }
    // Delay engagement, never queue inputs. Use the latest controls for the
    // fraction of this simulation tick left after the delay.
    Input applied = input;
    if (lag_remaining_ms_ > 0) {
        double dt = interval*1000;
        double active = dt-lag_remaining_ms_;
        if (std::abs(active) < 1e-9) active = 0; // Round-off at a tick boundary.
        lag_remaining_ms_ = std::max(0.,-active);
        applied.throttle *= std::max(0.,active)/dt;
    }
    return applied;
}

void World::step() {
    display_.reset();
    const double interval = next_step_interval();
    if (pending_) apply_configuration(std::move(*pending_));
    const auto& f = configuration.fidelity;
    ObjectImpact hit;
    auto impact = f.object_motion && !objects_.objects.empty() ? &hit : nullptr;
    bool approaching = !last_step.contact_limited && applied_speed_ != 0;
    if (f.drive_model == "rc") {
        last_step = step_rc(pose,input,configuration.vehicle,*configuration.map,f.rc,
                            f.startup_lag_ms/1000,interval,rc_,applied_,impact);
    } else {
        applied_ = drive_input(interval);
        double active = interval;
        if (impact && applied_.throttle > 0) active *= applied_.throttle/input.throttle;
        last_step = step_vehicle_detailed(pose,applied_,configuration.vehicle,*configuration.map,impact,active);
        if (drive_direction_ == 0 || applied_.throttle == 0)
            applied_ = {false,false,input.steering,0};
    }
    applied_speed_ = last_step.signed_distance*configuration.fps;
    pose = last_step.pose;
    // A car already pressed against a surface has no incoming momentum.
    // Retain a real approach ending exactly at the preceding tick boundary.
    if (last_step.signed_distance == 0 && !approaching) hit = {};
    if (hit.speed > 0 || (objects_.revision && last_step.signed_distance != 0))
        apply_impact(configuration.map,objects_,pose,configuration.vehicle,hit);
    ++frame;
    applied_command_sequence = command_sequence;
    simulation_time += interval;
}

Json World::configure(const Json& patch) {
    require_keys(patch,{"vehicle","camera","materials","fps","fidelity"});
    // Validate before merge_patch can erase an invalid null or unknown key.
    if (patch.contains("fidelity")) read_fidelity(patch.at("fidelity"));
    Json next = pending_ ? pending_->document : configuration.document;
    next.merge_patch(patch);
    auto candidate = load_configuration(next,*assets);
    validate_start_poses(candidate);
    if (objects_.revision) candidate.map = position_objects(candidate.map,objects_);
    validate_vehicle_pose(pose,candidate.vehicle,*candidate.map);
    if (playing) pending_ = std::move(candidate);
    else apply_configuration(std::move(candidate));
    return {{"configurationRevision",revision+(playing ? 1 : 0)}, {"effectiveFrameIndex",frame+(playing ? 1 : 0)}};
}

Json World::object_state() const {
    Json entries = Json::array();
    for (const auto& object : objects_.objects) {
        entries.push_back({{"index",object.index},{"x",object.position.x},{"z",object.position.z},
                           {"latched",object.latched}});
    }
    return {{"revision",objects_.revision},{"objects",std::move(entries)}};
}

void World::set_display_objects(const Json& state) {
    require_keys(state,{"revision","objects"});
    const auto& entries = state.at("objects");
    if (!state.at("revision").is_number_unsigned() || !entries.is_array() ||
        entries.size() != objects_.objects.size())
        throw std::invalid_argument("Invalid object motion state");
    auto next = objects_;
    next.revision = state.at("revision").get<uint64_t>();
    if (next.revision > frame || (entries.empty() && next.revision))
        throw std::invalid_argument("Invalid object motion revision");
    double distance = 0;
    std::size_t changes = 0;
    for (std::size_t i=0;i<entries.size();++i) {
        auto& object = next.objects[i];
        const auto& value = entries[i];
        require_keys(value,{"index","x","z","latched"});
        if (!value.at("index").is_number_unsigned() || value.at("index") != object.index ||
            !value.at("latched").is_boolean())
            throw std::invalid_argument("Invalid object motion entry");
        object.position = {number(value,"x",-1000,1000),number(value,"z",-1000,1000)};
        object.latched = value.at("latched").get<bool>();
        auto origin = configuration.map->objects[object.index].motion->origin;
        double offset = std::hypot(object.position.x-origin.x,object.position.z-origin.z);
        distance += offset;
        if (object.latched || offset > 0) ++changes;
    }
    if (changes > next.revision || distance > max_object_slide*next.revision+1e-9)
        throw std::invalid_argument("Impossible object displacement");
    auto map = position_objects(configuration.map,next);
    validate_vehicle_pose(pose,configuration.vehicle,*map);
    configuration.map = std::move(map);
    objects_ = std::move(next);
}

FidelityState World::fidelity_state() const {
    GroundContact ground{};
    if (const auto& floor = configuration.map->raised_floor)
        ground = ground_contact(pose,configuration.vehicle.wheelbase,*floor);
    if (display_)
        return {ground.lift,ground.pitch_up,display_->lag_ms,applied_speed_,display_->motor_speed};
    if (configuration.fidelity.drive_model == "rc")
        return {ground.lift,ground.pitch_up,rc_.lag_remaining*1000,applied_speed_,rc_.speed};
    return {ground.lift,ground.pitch_up,lag_remaining_ms_,applied_speed_,applied_speed_};
}

CameraPose World::camera_pose() const {
    CameraPose camera{{pose.position.x,configuration.camera_height,pose.position.z},pose.direction,configuration.projection};
    if (configuration.map->raised_floor) {
        auto state = fidelity_state();
        camera.position.y += state.lift;
        camera.projection.pitch_down -= state.pitch_up;
    }
    return camera;
}

Exposure World::exposure() const {
    const auto& document = configuration.document;
    const auto seed = document.at("materials").at("seed").get<uint64_t>();
    return {configuration.map->light.lux,document.at("camera").at("vignette").get<double>(),(seed<<32)^frame};
}

Json vehicle_pose_json(const VehiclePose& pose) {
    return {{"x",pose.position.x},{"z",pose.position.z},
            {"directionX",pose.direction.x},{"directionZ",pose.direction.z}};
}

Json World::input_json() const {
    return {{"source","ws"},{"forward",input.forward},{"reverse",input.reverse},{"steering",input.steering},
            {"motion",input.forward ? "forward" : input.reverse ? "reverse" : "none"},{"throttle",input.throttle}};
}
Json World::identity() const { return {{"gameId","chase"},{"simulationEpoch",epoch},{"frameIndex",frame}}; }
Json World::fingerprint() const {
    return {{"gameId","chase"},{"scenarioId",configuration.document["scenarioId"]},{"simulationEpoch",epoch},
        {"playback",{{"frameIndex",frame},{"phase","running"},{"pendingAction",false}}},
        {"controlSource","ws"},{"controlInput",input_json()},{"actorId","chaser"},{"cameraId","front_camera"}};
}
Json World::state() const {
    return {{"gameId","chase"},{"backend","native"},{"playback",{{"isPlaying",playing},{"playbackRate",1}}},
        {"playSidebarSections",Json::array({{{"rows",Json::array({
            {{"id","scenario-select"},{"value",configuration.document["scenarioId"]}},
            {{"id","chaser-control-source"},{"value","ws"}}})}}})}};
}
Json World::debug() const {
    auto result = identity();
    result.update({{"scenarioId",configuration.document["scenarioId"]},{"phase","running"},{"actionApplicationPending",false},
        {"actions",{{"chaserInput",input_json()},{"chaserAction",input_json()}}},
        {"native",native_state()}});
    return result;
}
Json World::native_state() const {
    Json result = {{"classification","non-sensor"},{"pose",vehicle_pose_json(pose)},
        {"settings",configuration.document},{"configurationRevision",revision},{"pendingConfiguration",pending_ ? pending_->document : Json(nullptr)},
        {"frameIdentity",identity()},{"simulationTimeSeconds",simulation_time},{"playing",playing},
        {"acceptedCommandSequence",command_sequence},{"appliedCommandSequence",applied_command_sequence}};
    if (tracks_objects())
        result["objectMotion"] = object_state();
    if (configuration.document.contains("fidelity")) {
        auto state = fidelity_state();
        result["fidelity"] = {{"lift",state.lift},{"pitchUpRadians",state.pitch_up},
                              {"lagRemainingMs",state.lag_remaining_ms},{"appliedSpeedUnitsPerSecond",state.applied_speed}};
        if (configuration.fidelity.drive_model == "rc") {
            double duty = (int(applied_.forward)-int(applied_.reverse))*applied_.throttle;
            result["fidelity"].update({{"motorSpeedUnitsPerSecond",state.motor_speed},{"appliedThrottle",duty},
                {"appliedSteering",applied_.steering},{"braking",rc_.braking},
                {"reverseDelayRemainingSeconds",rc_.reverse_remaining},{"tractionLimited",rc_.traction_limited}});
        }
    }
    return result;
}
}
