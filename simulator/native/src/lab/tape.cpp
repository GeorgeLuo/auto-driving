#include "lab/tape.hpp"
#include "lab/files.hpp"
#include "server/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace sim::lab {
namespace {

constexpr std::size_t max_bytes = 16 * 1024 * 1024;
constexpr auto max_uint32 = std::numeric_limits<std::uint32_t>::max();

std::uint64_t count(const Json& value, std::uint64_t limit, const char* field) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > limit)
        throw std::invalid_argument(std::string("Invalid tape integer: ") + field);
    return value.get<std::uint64_t>();
}

Json read_tape(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) throw std::invalid_argument("Expected a tape file");
    auto size = std::filesystem::file_size(path);
    if (size > max_bytes) throw std::invalid_argument("Tape exceeds 16 MiB");
    std::string bytes(size, '\0');
    std::ifstream file(path, std::ios::binary);
    if (!file.read(bytes.data(), bytes.size()) || file.peek() != std::char_traits<char>::eof() || file.bad())
        throw std::runtime_error("Cannot read complete tape");
    // At most one run of four values and one camera stamp per step.
    return recording_json(bytes,32,7*Tape::max_steps+100000);
}

Json capture_record(const Tape::LockstepCapture& capture) {
    const auto& image = capture.image;
    Json record = {{"width",image.width},{"height",image.height},{"quality",image.quality},
                   {"rendering",rendering_name(image.rendering)},{"format",capture.decoded ? "rgb8" : "jpeg"},
                   {"frames",capture.frames}};
    if (image.rendering == Rendering::picar) record["surfaceVersion"] = 2;
    record["checksum"] = recording_checksum(record.dump());
    return record;
}

Tape::LockstepCapture read_capture(const Json& record, std::size_t steps) {
    const auto& frames = record.at("frames");
    if (!frames.is_array() || frames.size() > steps+1)
        throw std::invalid_argument("Invalid lockstep exposure count");
    Tape::LockstepCapture capture{image_request(record),record.at("format") == "rgb8"};
    for (const auto& frame : frames) {
        const auto index = count(frame,steps,"lockstep frame");
        if (!capture.frames.empty() && index <= capture.frames.back())
            throw std::invalid_argument("Lockstep exposures must be in step order");
        capture.frames.push_back(static_cast<std::uint32_t>(index));
    }
    if (capture_record(capture) != record) throw std::invalid_argument("Invalid lockstep capture record");
    return capture;
}

void write_tape(const std::filesystem::path& path, const std::string& bytes, Tape::Write mode) {
    if (bytes.size() > max_bytes) throw std::length_error("Tape exceeds 16 MiB");
    auto status = std::filesystem::symlink_status(path);
    if (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status))
        throw std::invalid_argument("Expected a regular tape destination");
    // Stage beside the destination so a failed write never truncates a good run.
    auto stage = path.parent_path() / (".tape-" + new_epoch());
    auto file = stage / "run.json";
    if (!std::filesystem::create_directory(stage)) throw std::runtime_error("Cannot stage tape");
    std::error_code ignored;
    try {
        std::ofstream output(file, std::ios::binary);
        output.write(bytes.data(), bytes.size());
        output.close();
        if (!output) throw std::runtime_error("Cannot write complete tape");
        if (mode == Tape::Write::create_new) {
            // Link the complete file in one operation. A second process
            // finishing at the same path cannot replace the first result.
            std::filesystem::create_hard_link(file, path);
            std::filesystem::remove(file, ignored);
        } else {
            std::filesystem::rename(file, path);
        }
    } catch (...) {
        std::filesystem::remove(file, ignored);
        std::filesystem::remove(stage, ignored);
        throw;
    }
    std::filesystem::remove(stage, ignored);
}

int direction(const Input& input) {
    return input.forward ? 1 : input.reverse ? -1 : 0;
}

bool same(const Input& a, const Input& b) {
    return direction(a) == direction(b) && a.steering == b.steering && a.throttle == b.throttle;
}

double distance(Vec a, Vec b) {
    return std::hypot(a.x - b.x, a.z - b.z);
}

// FNV-1a over the configuration and every transition. Include commands even
// when lag, contact or zero throttle leaves the final pose unchanged.
void mix(std::uint32_t& trace, std::uint8_t byte) {
    trace = (trace ^ byte) * 16777619u;
}

void mix_number(std::uint32_t& trace, double value) {
    static_assert(sizeof(double) == sizeof(std::uint64_t) && std::numeric_limits<double>::is_iec559);
    std::uint64_t bits = 0;
    if (value != 0) std::memcpy(&bits, &value, sizeof(bits)); // canonicalize signed zero
    for (int i = 0; i < 8; ++i, bits >>= 8) mix(trace, static_cast<std::uint8_t>(bits));
}

} // namespace

Json recorded_input(const Input& input) {
    return {{"forward",input.forward},{"reverse",input.reverse},
            {"steering",input.steering},{"throttle",input.throttle}};
}

Tape::Tape(Json configuration) : configuration_(std::move(configuration)) {
    // Check the envelope without an asset directory. World validates the
    // complete document with the chosen catalog before replay can advance.
    const auto& c = configuration_;
    require_keys(c, {"scenarioId","map","spawn","tour","vehicle","camera","materials","fps","fidelity"});
    if (!c.at("scenarioId").is_string() || c.at("scenarioId").get_ref<const std::string&>().empty())
        throw std::invalid_argument("Invalid tape scenarioId");
    for (auto key : {"map", "vehicle", "camera", "materials"}) {
        if (!c.at(key).is_object() || c.at(key).empty())
            throw std::invalid_argument("Invalid tape configuration field: " + std::string(key));
    }
    if (c.contains("fidelity")) read_fidelity(c.at("fidelity"));
    number(c, "fps", 1, 1000);
    count(c.at("materials").at("seed"), max_uint32, "materials.seed");
    const auto& spawn = c.at("spawn");
    require_keys(spawn, {"x","z","headingRadians"});
    double angle = number(spawn, "headingRadians", -2*pi, 2*pi);
    pose_ = {{number(spawn, "x", -1000, 1000), number(spawn, "z", -1000, 1000)},
             {std::cos(angle), std::sin(angle)}};
    auto bytes = c.dump();
    if (bytes.size() > 1024 * 1024) throw std::length_error("Tape configuration exceeds 1 MiB");
    for (unsigned char byte : bytes) mix(trace_, byte);
}

Tape::Tape(Json configuration, ImageRequest image, bool decoded)
    : Tape(std::move(configuration)) {
    if (!image.valid() || image.device != Device::native)
        throw std::invalid_argument("Expected a native lockstep image");
    lockstep_ = LockstepCapture{image,decoded};
}

void Tape::record_exposure() {
    if (!lockstep_ || (!lockstep_->frames.empty() && lockstep_->frames.back() == size()))
        throw std::logic_error("Unexpected lockstep exposure");
    lockstep_->frames.push_back(static_cast<std::uint32_t>(size()));
}

Json Tape::comparison_configuration(const Json& fidelity_overrides) const {
    // Check the overrides before merge_patch can silently erase a null.
    read_fidelity(fidelity_overrides);
    auto changed = configuration_;
    changed["fidelity"].merge_patch(fidelity_overrides);
    return changed;
}

Input Tape::input_at(std::size_t step) const {
    if (step >= size()) throw std::out_of_range("Step outside tape");
    return std::upper_bound(runs_.begin(), runs_.end(), step,
        [](std::size_t n, const Run& run) { return n < run.end; })->input;
}

void Tape::append(const World& world) {
    if (size() == max_steps) throw std::length_error("Tape step limit reached");
    if (world.frame != size() + 1) throw std::invalid_argument("Tape requires consecutive steps from spawn");
    if ((size() == 0 || world.revision != 0) && world.configuration.document != configuration_)
        throw std::invalid_argument("Configuration changed during recording");
    const auto& input = world.input;
    if ((input.forward && input.reverse) || !(input.steering >= -1 && input.steering <= 1) ||
        !(input.throttle >= 0 && input.throttle <= 1))
        throw std::invalid_argument("Invalid tape input");

    if (runs_.empty() || !same(runs_.back().input, input)) runs_.push_back({size()+1, input});
    else ++runs_.back().end;

    length_ += distance(pose_.position, world.pose.position);
    pose_ = world.pose;
    seconds_ = world.simulation_time;
    contacts_ += world.last_step.contact_limited;
    auto state = world.fidelity_state();
    peak_lift_ = std::max(peak_lift_, state.lift);
    peak_pitch_ = std::max(peak_pitch_, std::abs(state.pitch_up));
    mix(trace_, direction(input) + 1);
    mix(trace_, world.last_step.contact_limited);
    for (double v : {input.steering, input.throttle, pose_.position.x, pose_.position.z,
                     pose_.direction.x, pose_.direction.z, state.lift, state.pitch_up,
                     state.lag_remaining_ms, state.applied_speed})
        mix_number(trace_, v);
    if (world.tracks_objects()) {
        // Distinguish a bump even when the car ends the tick at the same
        // point. Latches affect whether a later collision can move a prop.
        const auto& state = world.object_motion();
        mix_number(trace_,state.revision);
        for (const auto& object : state.objects) {
            mix_number(trace_,object.index);
            mix_number(trace_,object.position.x);
            mix_number(trace_,object.position.z);
            mix(trace_,object.latched);
        }
    }
    if (world.configuration.fidelity.drive_model == "rc") {
        auto applied = world.applied_input();
        mix(trace_,direction(applied)+1);
        for (double v : {state.motor_speed,applied.steering,applied.throttle}) mix_number(trace_,v);
    }
}

Json Tape::evaluator() const {
    return {{"classification","non-sensor"}, {"contactLimitedSteps",contacts_},
            {"peakLift",peak_lift_}, {"peakAbsPitchRadians",peak_pitch_},
            {"pathLength",length_}, {"simulationTimeSeconds",seconds_}, {"trace32",trace_},
            {"finalPose",vehicle_pose_json(pose_)}};
}

void Tape::save(const std::filesystem::path& path, Write mode) const {
    Json runs = Json::array();
    std::size_t previous = 0;
    for (const auto& run : runs_) {
        const auto& input = run.input;
        runs.push_back({run.end - previous, direction(input), input.steering, input.throttle});
        previous = run.end;
    }
    Json document = {{"schemaVersion",1}, {"configuration",configuration_}, {"steps",size()},
                     {"evaluator",evaluator()}};
    document["runs"] = std::move(runs);
    if (lockstep_) document["lockstep"] = capture_record(*lockstep_);
    write_tape(path, document.dump() + "\n", mode);
}

Tape Tape::load(const std::filesystem::path& path) {
    auto document = read_tape(path);
    require_keys(document, {"schemaVersion","configuration","steps","runs","evaluator","lockstep"});
    if (count(document.at("schemaVersion"), max_uint32, "schemaVersion") != 1)
        throw std::invalid_argument("Unsupported tape schemaVersion");
    Tape tape(std::move(document.at("configuration")));
    auto steps = count(document.at("steps"), max_steps, "steps");
    if (document.contains("lockstep")) tape.lockstep_ = read_capture(document.at("lockstep"),steps);
    const auto& runs = document.at("runs");
    if (!runs.is_array() || runs.size() > steps) throw std::invalid_argument("Invalid tape runs");
    for (const auto& run : runs) {
        if (!run.is_array() || run.size() != 4) throw std::invalid_argument("Invalid tape run");
        std::size_t length = count(run[0], steps - tape.size(), "run length");
        if (!length || !run[1].is_number_integer() || !run[2].is_number() || !run[3].is_number())
            throw std::invalid_argument("Invalid tape command or run length");
        double motion = run[1].get<double>();
        double steering = run[2].get<double>();
        double throttle = run[3].get<double>();
        if (std::abs(motion) > 1 || std::abs(steering) > 1 || throttle < 0 || throttle > 1)
            throw std::invalid_argument("Tape command outside range");
        Input input{motion == 1, motion == -1, steering, throttle};
        tape.runs_.push_back({tape.size()+length, input});
    }
    if (tape.size() != steps) throw std::invalid_argument("Tape step count mismatch");

    const auto& result = document.at("evaluator");
    require_keys(result, {"classification","contactLimitedSteps","pathLength","simulationTimeSeconds",
                          "peakLift","peakAbsPitchRadians","trace32","finalPose"});
    if (result.at("classification") != "non-sensor") throw std::invalid_argument("Invalid tape classification");
    tape.contacts_ = count(result.at("contactLimitedSteps"), steps, "contactLimitedSteps");
    tape.trace_ = count(result.at("trace32"), max_uint32, "trace32");
    tape.peak_lift_ = number(result, "peakLift", 0, 1000);
    tape.peak_pitch_ = number(result, "peakAbsPitchRadians", 0, pi);
    tape.length_ = number(result, "pathLength", 0, steps * 1500); // map diagonal < 1500
    tape.seconds_ = number(result, "simulationTimeSeconds", 0, steps);
    const auto& pose = result.at("finalPose");
    require_keys(pose, {"x","z","directionX","directionZ"});
    tape.pose_ = {{number(pose, "x", -1000, 1000), number(pose, "z", -1000, 1000)},
                  {number(pose, "directionX", -1, 1), number(pose, "directionZ", -1, 1)}};
    return tape;
}

namespace {
struct Trial {
    World world;
    Tape measured;
    Vec spawn;

    Trial(const Json& document, std::shared_ptr<const AssetCatalog> assets)
        : world(document, std::move(assets)), measured(document), spawn(world.pose.position) {}

    void step(Input input) {
        world.input = input;
        world.step();
        measured.append(world);
    }

    Json summary() const {
        const auto& f = world.configuration.fidelity;
        Json settings = {{"floorTexture",f.floor_texture},{"raisedFloor",f.raised_floor},{"startupLagMs",f.startup_lag_ms}};
        if (f.drive_model == "rc") {
            settings["driveModel"] = "rc";
            settings["rc"] = world.configuration.document.at("fidelity").value("rc",Json::object());
        }
        if (f.object_motion) settings["objectMotion"] = true;
        Json result = {{"fidelity",settings},{"displacement",distance(spawn,world.pose.position)},
                       {"evaluator",measured.evaluator()}};
        if (world.tracks_objects()) result["objectMotion"] = world.object_state();
        return result;
    }
};
}

void Separation::measure(Vec a, Vec b) {
    current = distance(a,b);
    peak = std::max(peak,current);
    squared_ += current * current;
    ++steps_;
}

double Separation::rms() const {
    return steps_ ? std::sqrt(squared_ / steps_) : 0.;
}

Json replay(const Tape& tape, std::shared_ptr<const AssetCatalog> assets, const Json& fidelity_overrides) {
    if (!assets) throw std::invalid_argument("Replay requires an asset catalog");
    const auto& config = tape.configuration();
    Trial baseline(config, assets);
    std::optional<Trial> trial;
    if (fidelity_overrides != Json::object())
        trial.emplace(tape.comparison_configuration(fidelity_overrides), assets);

    Separation gap;
    for (std::size_t i = 0; i < tape.size(); ++i) {
        const auto input = tape.input_at(i);
        baseline.step(input);
        if (trial) {
            trial->step(input);
            gap.measure(baseline.world.pose.position,trial->world.pose.position);
        }
    }
    auto summary = baseline.summary();
    bool verified = summary.at("evaluator") == tape.evaluator();
    Json report = {{"classification","non-sensor"}, {"scenarioId",config.at("scenarioId")},
                   {"seed",config.at("materials").at("seed")}, {"fps",config.at("fps")},
                   {"steps",tape.size()}, {"verified",verified}, {"baseline",std::move(summary)}};
    if (tape.lockstep()) {
        report["controller"] = "lockstep";
        report["exposures"] = tape.lockstep()->frames.size();
    }
    if (!verified) report["expected"] = tape.evaluator();
    else if (trial) {
        report["counterfactual"] = trial->summary();
        report["separation"] = {{"final",gap.current}, {"max",gap.peak}, {"rms",gap.rms()}};
    }
    return report;
}

}
