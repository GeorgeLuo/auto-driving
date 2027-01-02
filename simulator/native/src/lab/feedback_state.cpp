#include "lab/feedback_state.hpp"
#include "lab/drive_pair.hpp"
#include "lab/files.hpp"
#include "server/observer.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
constexpr auto tape_name = "tape.json";
constexpr std::array<const char*,2> pair_names{"left","right"};

void require(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}

// The tape cannot attest to presentation choices such as mode, pause or
// A/B selection. Check accidental edits even when reading this object alone.
Json checked_state(Json state) {
    state["stateFnv32"] = recording_checksum(state.dump());
    return state;
}

Json header(const World& world, const std::string& mode, const char* displayed, bool remote = false) {
    const auto& config = world.configuration.document;
    return {{"classification","non-sensor"},{"mode",mode},{"frame",world.frame},
            {"reproducible",mode != "watch"},{"remote",remote},{"displayed",displayed},
            {"scenarioId",config.at("scenarioId")},{"seed",config.at("materials").at("seed")},
            {"simulationTimeSeconds",world.simulation_time},{"pose",vehicle_pose_json(world.pose)}};
}

Json local_world(const World& world, const Tape* tape) {
    const auto& step = world.last_step;
    auto motion = world.fidelity_state();
    Json fidelity = {{"lift",motion.lift},{"pitchUpRadians",motion.pitch_up},
                     {"appliedSpeedUnitsPerSecond",motion.applied_speed},{"lagRemainingMs",motion.lag_remaining_ms}};
    if (world.configuration.fidelity.drive_model == "rc")
        fidelity = world.native_state().at("fidelity");
    if (world.tracks_objects()) fidelity["objectMotion"] = world.object_state();
    return {{"configuration",world.configuration.document},{"frame",world.frame},
            {"simulationTimeSeconds",world.simulation_time},{"pose",vehicle_pose_json(world.pose)},
            {"requested",tape && tape->size() ? recorded_input(tape->input_at(tape->size()-1)) : Json(nullptr)},
            {"currentInput",recorded_input(world.input)},{"applied",recorded_input(world.applied_input())},
            {"fidelity",std::move(fidelity)},
            {"outcome",{{"intendedDistance",step.intended_distance},{"signedDistance",step.signed_distance},
                        {"yawDelta",step.yaw_delta},{"travelFraction",step.travel_fraction},
                        {"contactLimited",step.contact_limited}}}};
}

Json preview(const World& world) {
    require(!world.frame && !world.simulation_time,"Expected a preview at spawn");
    auto state = header(world,"preview","preview");
    state["preview"] = local_world(world,nullptr);
    return state;
}

Json watch(const World& world, bool remote) {
    auto state = header(world,"watch","watch",remote);
    // Even a locally hosted watch discloses only the observer channel.
    state["observer"] = observer_update(world,Json::object());
    state["requested"] = nullptr;
    state["applied"] = recorded_input(world.applied_input());
    return state;
}

Json run(const std::string& mode, const Tape& tape, const World& a, const World* b,
         const Separation& gap, bool alternate) {
    require(a.frame == tape.size() && a.configuration.document == tape.configuration(),
            "Feedback does not match the executed prefix");
    require((!alternate || b) && (!b || (mode == "replay" && b->frame == a.frame)),
            "Invalid feedback comparison");
    auto state = header(alternate ? *b : a,mode,alternate ? "B" : "A");
    state.update({{"playing",a.playing},{"tape",tape_name},{"tapeWorld","A"},{"evaluator",tape.evaluator()},
                  {"a",local_world(a,&tape)},{"b",nullptr},{"separation",nullptr}});
    if (b) {
        state["b"] = local_world(*b,&tape);
        state["separation"] = {{"final",gap.current},{"max",gap.peak},{"rms",gap.rms()}};
    }
    return state;
}

Json reconstruct(const fs::path& path, const Json& state, std::shared_ptr<const AssetCatalog> assets,
                 const Drive::TickObserver& check_tick) {
    const auto mode = state.at("mode").get<std::string>();
    if (mode == "watch" || mode == "preview") {
        require(!fs::exists(fs::symlink_status(path)),"Unexpected feedback tape");
        if (mode == "watch")
            return watch(observer_world(state.at("observer"),nullptr,assets),state.at("remote").get<bool>());
        return preview(World(state.at("preview").at("configuration"),assets));
    }

    require(mode == "drive" || mode == "sprint" || mode == "replay","Invalid local feedback mode");
    require(state.at("tape") == tape_name && fs::is_regular_file(fs::symlink_status(path)),
            "Missing or linked feedback tape");
    const auto tape = Tape::load(path);
    require(state.at("frame") == tape.size() && state.at("evaluator") == tape.evaluator() &&
            state.at("a").at("configuration") == tape.configuration(),"Feedback tape mismatch");
    World a(tape.configuration(),assets);
    const auto limit = mode == "sprint" ? std::ceil(Drive::sprint_seconds * a.configuration.fps) : Tape::max_steps;
    require(tape.size() <= limit,"Feedback exceeds drive duration");
    std::optional<World> b;
    Separation gap;
    if (!state.at("b").is_null()) {
        require(mode == "replay","Unexpected comparison");
        // Only the fidelity patch may differ. Always inherit A's spawn, map, seed and clock.
        const auto& config = state.at("b").at("configuration");
        auto changed = tape.comparison_configuration(config.at("fidelity"));
        require(changed == config,"Comparison changes more than fidelity");
        b.emplace(changed,assets);
    }

    Tape measured(tape.configuration());
    for (std::size_t i = 0; i < tape.size(); ++i) {
        a.input = tape.input_at(i);
        a.step();
        measured.append(a);
        if (b) {
            b->input = a.input;
            b->step();
            gap.measure(a.pose.position,b->pose.position);
        }
        if (check_tick) check_tick(a,b ? &*b : nullptr);
    }
    require(measured.evaluator() == tape.evaluator(),"Feedback trajectory mismatch");
    // Pausing a manual drive clears the live controls until the next tick.
    // Reconstruct the completed tick first, then accept only that neutral reset.
    a.playing = state.at("playing").get<bool>();
    require(tape.size() < limit || !a.playing,"Completed drive cannot be playing");
    if (mode != "replay" && tape.size() < limit && state.at("a").at("currentInput") == recorded_input(Input{}))
        a.input = {};
    return run(mode,measured,a,b ? &*b : nullptr,gap,state.at("displayed") == "B");
}
}

namespace {
Json pair_state(const std::array<const Tape*,2>& tapes, const std::array<const World*,2>& worlds,
                std::size_t steps, std::size_t delay, std::size_t position) {
    const auto* any = tapes[0] ? tapes[0] : tapes[1];
    const auto length = [](const Tape* tape) { return tape ? tape->size() : 0; };
    require(any && position <= std::max(length(tapes[0]),length(tapes[1])),"Invalid drives in feedback");
    const auto& config = any->configuration();
    Json state = {{"classification","non-sensor"},{"mode","comparison"},{"frame",position},{"reproducible",true},
                  {"scenarioId",config.at("scenarioId")},{"seed",config.at("materials").at("seed")},
                  {"schedule",{{"steps",steps},{"delay",delay}}},{"firstDifferentStep",nullptr}};
    for (int i : {0,1}) {
        auto& side = state[pair_names[i]];
        if (!tapes[i]) continue;
        const auto& tape = *tapes[i];
        require(follows_schedule(tape,steps,delay),"Feedback tape does not follow its schedule");
        const auto& image = tape.lockstep()->image;
        const Json camera = {{"width",image.width},{"height",image.height},{"jpegQuality",image.quality},
                             {"rendering",rendering_name(image.rendering)}};
        if (!state.contains("camera")) state["camera"] = camera;
        else require(state.at("camera") == camera,"Feedback tapes use different cameras");
        const auto now = moment_at(tape,steps,delay,position);
        require(worlds[i] && worlds[i]->frame == now.state && worlds[i]->configuration.document == config &&
                tape.configuration() == config,"Feedback does not match the drives of one start");
        auto car = local_world(*worlds[i],nullptr);
        for (const char* key : {"configuration","requested","currentInput"}) car.erase(key);
        const auto input = [](const std::optional<Input>& command) { return command ? recorded_input(*command) : Json(nullptr); };
        const auto step = [&](const std::optional<std::size_t>& image) {
            return image ? Json(tape.lockstep()->frames.at(*image)) : Json(nullptr);
        };
        side = {{"tape",std::string(pair_names[i])+".json"},{"steps",tape.size()},{"evaluator",tape.evaluator()},
                {"exposures",tape.lockstep()->frames.size()},{"imageStep",step(now.image)},{"sourceStep",step(now.source)},
                {"previous",input(now.previous)},{"command",input(now.command)},{"car",std::move(car)}};
    }
    if (tapes[0] && tapes[1])
        if (const auto differs = first_difference(*tapes[0],*tapes[1])) state["firstDifferentStep"] = *differs;
    return state;
}

Json reconstruct_pair(const fs::path& dir, const Json& state, const std::shared_ptr<const AssetCatalog>& assets) {
    const auto& schedule = state.at("schedule");
    for (const char* key : {"steps","delay"}) require(schedule.at(key).is_number_unsigned(),"Invalid feedback schedule");
    const auto position = state.at("frame").get<std::size_t>();
    std::array<std::optional<Tape>,2> tapes;
    std::array<std::optional<World>,2> worlds;
    for (int i : {0,1}) {
        const auto path = dir/(std::string(pair_names[i])+".json");
        if (state.at(pair_names[i]).is_null()) {
            require(!fs::exists(fs::symlink_status(path)),"Unexpected feedback tape");
            continue;
        }
        require(fs::is_regular_file(fs::symlink_status(path)),"Missing or linked feedback tape");
        const auto& tape = tapes[i].emplace(Tape::load(path));
        require(tape.lockstep().has_value(),"The feedback tape has no camera record");
        World world(tape.configuration(),assets);
        Tape measured(tape.configuration());
        const auto at = std::min(position,tape.size());
        if (!at) worlds[i] = world;
        for (std::size_t step=0;step<tape.size();++step) {
            world.input = tape.input_at(step);
            world.step();
            measured.append(world);
            if (world.frame == at) worlds[i] = world;
        }
        require(measured.evaluator() == tape.evaluator(),"Feedback trajectory mismatch");
    }
    return pair_state({tapes[0] ? &*tapes[0] : nullptr,tapes[1] ? &*tapes[1] : nullptr},
                      {worlds[0] ? &*worlds[0] : nullptr,worlds[1] ? &*worlds[1] : nullptr},
                      schedule.at("steps").get<std::size_t>(),schedule.at("delay").get<std::size_t>(),position);
}
}

Json save_pair_state(const fs::path& dir, const std::array<const Tape*,2>& tapes, const std::array<const World*,2>& worlds,
                     std::size_t steps, std::size_t delay, std::size_t position) {
    auto state = pair_state(tapes,worlds,steps,delay,position);
    for (int i : {0,1}) if (tapes[i]) tapes[i]->save(dir/(std::string(pair_names[i])+".json"),Tape::Write::create_new);
    return checked_state(std::move(state));
}

Json save_feedback_state(const fs::path& dir, const World& displayed, const Drive* drive,
                         bool alternate, bool remote) {
    const auto path = dir/tape_name;
    require(fs::is_directory(fs::symlink_status(dir)) && !fs::exists(fs::symlink_status(path)),
            "Expected a fresh feedback directory");
    require(!remote || (drive && drive->mode() == Mode::watch),"Remote feedback requires watch");
    require(!alternate || (drive && drive->comparison()),"Missing comparison");
    if (!drive) return checked_state(preview(displayed));

    const auto& other = drive->comparison();
    const auto& selected = alternate ? other->world : drive->world();
    require(&displayed == &selected ||
            (observer_update(displayed,Json::object()) == observer_update(selected,Json::object()) &&
             (drive->mode() == Mode::watch || recorded_input(displayed.input) == recorded_input(selected.input))),
            "Feedback display does not match the selected world");
    if (drive->mode() == Mode::watch) return checked_state(watch(displayed,remote));

    const auto* tape = drive->executed_tape();
    require(tape,"Missing executed commands");
    const auto mode = drive->mode() == Mode::drive ? "drive" :
                      drive->mode() == Mode::sprint ? "sprint" : "replay";
    auto state = run(mode,*tape,drive->world(),other ? &other->world : nullptr,
                     other ? other->gap : Separation{},alternate);
    tape->save(path);
    return checked_state(std::move(state));
}

Json verify_feedback_state(const fs::path& dir, const Json& state,
                           std::shared_ptr<const AssetCatalog> assets,
                           const Drive::TickObserver& check_tick) {
    require(assets && fs::is_directory(fs::symlink_status(dir)),"Expected feedback directory and assets");
    require(state.at("classification") == "non-sensor" && state.at("frame").is_number_unsigned(),
            "Invalid feedback metadata");
    auto result = checked_state(state.at("mode") == "comparison" ? reconstruct_pair(dir,state,assets)
                                                                  : reconstruct(dir/tape_name,state,assets,check_tick));
    require(result.dump() == state.dump(),"Feedback state mismatch");

    // The full scene documents remain in the saved report. Keep the reader concise.
    for (auto key : {"a","b","preview"})
        if (result.contains(key) && result.at(key).is_object()) result.at(key).erase("configuration");
    if (result.contains("observer")) result.at("observer").erase("settings");
    result["verified"] = result.at("reproducible") == true ? Json(true) : Json(nullptr);
    return result;
}
}
