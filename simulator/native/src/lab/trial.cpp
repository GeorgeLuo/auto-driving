#include "lab/trial.hpp"
#include "lab/files.hpp"
#include "lab/images.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
using Catalog = std::shared_ptr<const AssetCatalog>;
constexpr std::size_t max_jpeg = 1024 * 1024;
constexpr std::size_t max_images_bytes = 256 * max_jpeg;

void require(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}

Json metadata(std::string_view text) {
    return recording_json(text,8,16384);
}

void validate_sample(const Json& sample) {
    if (sample.is_null()) return;
    require_keys(sample, {"sourceTimeUs","availableTimeUs","playerView"});
    for (auto key : {"sourceTimeUs","availableTimeUs"})
        if (sample.contains(key)) {
            require(sample.at(key).is_number_integer(), "Camera times must be integer microseconds");
            number(sample, key, 0, 9007199254740991.);
        }
    if (sample.contains("sourceTimeUs") && sample.contains("availableTimeUs"))
        require(sample.at("sourceTimeUs") <= sample.at("availableTimeUs"), "Camera delivery precedes source");
    if (sample.contains("playerView"))
        require(sample.at("playerView").is_string() && sample.at("playerView").dump().size() <= 128,
                "Invalid player view");
}

void validate(EpisodeOptions& options, std::size_t total) {
    require(options.capture.is_null() || (options.capture.is_object() && options.capture.dump(2).size() <= 4096),
            "Invalid or oversized capture metadata");
    require(options.first < total, "Episode starts outside tape");
    if (!options.steps) options.steps = total - options.first;
    require(options.steps <= total - options.first && options.steps <= 20000, "Invalid episode length");
    require(options.stride >= 1 && options.stride <= 20000, "Invalid episode stride");
    require((options.steps-1)/options.stride < 4096, "Select fewer images or increase stride");
    require(options.image.valid(), "Invalid trial image settings");
}

void write_manifest(const fs::path& root, const Json& value) {
    write_recording_file(root/"manifest.json",value.dump(2)+"\n");
}

Bytes decode(const Bytes& bytes, const ImageRequest& request) {
    require(!bytes.empty() && bytes.size() <= max_jpeg, "Invalid JPEG size");
    return decode_jpeg(bytes,{request.width,request.height});
}

// Capture the context before touching world.input. The previous applied
// control includes the drivetrain response, even if today's command differs.
struct Before {
    std::size_t step;
    double time, dt;
    std::optional<Input> command, applied;
    VehiclePose start;
    Json object_motion;

    explicit Before(const World& world, bool sampled = true)
        : step(world.frame), time(world.simulation_time), dt(world.next_step_interval()), start(world.pose) {
        // Only evaluator rows include the loose items at exposure time.
        if (sampled && world.tracks_objects()) object_motion = world.object_state();
        if (step) {
            command = world.input;
            applied = world.applied_input();
        }
    }

    Json context(const Bytes& jpeg, const Json& sample = nullptr) const {
        return {{"step",step},{"timeSeconds",time},{"dtSeconds",dt},
                {"previousCommand",command ? recorded_input(*command) : Json(nullptr)},
                {"previousApplied",applied ? recorded_input(*applied) : Json(nullptr)},
                {"sample",sample},{"image",jpeg.empty() ? Json(nullptr) : Json(episode_image(step))},
                {"imageHash",jpeg.empty() ? Json(nullptr) : Json(recording_checksum(jpeg))}};
    }
};

struct Rows {
    Json observation, evaluator;
    Rows(const Before& before, const World& after, const Bytes& jpeg)
        : observation(before.context(jpeg)) {
        observation.update({{"command",recorded_input(after.input)},{"applied",recorded_input(after.applied_input())},
                            {"proposal",nullptr},{"reason",nullptr},{"decisionUs",nullptr}});
        const auto& step = after.last_step;
        auto state = after.fidelity_state();
        evaluator = {{"classification","non-sensor"},{"step",before.step},
                     {"pose",vehicle_pose_json(before.start)},{"nextPose",vehicle_pose_json(after.pose)},
                     {"signedDistance",step.signed_distance},{"yawDelta",step.yaw_delta},
                     {"contactLimited",step.contact_limited},{"travelFraction",step.travel_fraction},
                     {"lift",state.lift},{"pitchUpRadians",state.pitch_up},
                     {"appliedSpeed",state.applied_speed},{"motorSpeed",state.motor_speed},{"lagRemainingMs",state.lag_remaining_ms}};
        if (after.tracks_objects()) {
            if (!before.object_motion.is_null()) evaluator["objectMotion"] = before.object_motion;
            evaluator["nextObjectRevision"] = after.object_motion().revision;
        }
    }
};

Json manifest(const Tape& tape, const EpisodeOptions& options, const Renderer& renderer,
              const std::string& source, const std::string& controller, std::uint32_t samples_hash, bool original_manifest = false) {
    const auto& image = options.image;
    Json result = {{"schemaVersion",1},{"classification","non-sensor"},
                   {"cameraId","front_camera"},{"imageFormat","image/jpeg"},{"kind",source == "feedback" ? "branch" : controller},
                   {"first",options.first},{"steps",options.steps},{"stride",options.stride},
                   {"fps",tape.configuration().at("fps")},{"width",image.width},{"height",image.height},
                   {"quality",image.quality},{"device",device_name(image.device)},
                   {"renderer",renderer.id()},{"controller",controller},
                   {"capture",options.capture},{"samplesHash",samples_hash},
                   {"imageSource",source},{"verified",true},{"trace32",tape.evaluator().at("trace32")}};
    if (image.rendering != Rendering::standard) result["rendering"] = rendering_name(image.rendering);
    if (image.rendering == Rendering::picar && !original_manifest) result["surfaceVersion"] = 2;
    result["settingsHash"] = recording_checksum(result.dump());
    require(metadata(result.dump()) == result, "Invalid manifest metadata");
    return result;
}

struct Writer {
    fs::path root;
    std::ofstream observations, evaluator;
    std::size_t image_bytes = 0;
    std::uint32_t samples_hash = recording_offset;

    explicit Writer(const fs::path& directory) : root(directory) {
        fs::create_directories(root/"images");
        for (auto* stream : {&observations, &evaluator}) stream->exceptions(std::ios::failbit | std::ios::badbit);
        observations.open(root/"observations.jsonl", std::ios::binary);
        evaluator.open(root/"evaluator.jsonl", std::ios::binary);
    }

    void append(const Rows& rows, const Bytes& jpeg) {
        if (!jpeg.empty()) {
            require(jpeg.size() <= max_jpeg && jpeg.size() <= max_images_bytes-image_bytes,
                    "Episode exceeds JPEG budget");
            image_bytes += jpeg.size();
            samples_hash = recording_checksum(rows.observation.at("sample").dump(), recording_checksum(jpeg, samples_hash));
            write_recording_file(root/episode_image(rows.observation.at("step")),jpeg);
        }
        observations << rows.observation.dump() << '\n';
        evaluator << rows.evaluator.dump() << '\n';
    }

    void finish(const Tape& tape, const Json& document) {
        observations.close();
        evaluator.close();
        tape.save(root/"tape.json");
        write_manifest(root, document);
    }
};

void verify(const Tape& tape, const Catalog& assets) {
    require(replay(tape, assets).at("verified") == true, "Tape verification failed");
}
}

Json export_episode(const Tape& tape, const fs::path& output, Catalog assets,
                    const Renderer& renderer, const EpisodeOptions& requested) {
    auto options = requested;
    validate(options, tape.size());
    verify(tape, assets);
    World world(tape.configuration(), assets);
    RecordingOutput result(output);
    Writer writer(result.directory());
    for (std::size_t i = 0; i < options.first + options.steps; ++i) {
        if (i < options.first) {
            world.input = tape.input_at(i);
            world.step();
            continue;
        }
        const bool sample_frame = (i-options.first) % options.stride == 0;
        Before before(world,sample_frame);
        Bytes jpeg;
        if (sample_frame) {
            if (options.recorded_jpeg) {
                jpeg = options.recorded_jpeg(i);
                decode(jpeg, options.image);
            } else {
                jpeg = render_jpeg(world, renderer, options.image);
            }
        }
        world.input = tape.input_at(i);
        world.step();
        Rows rows(before, world, jpeg);
        if (!jpeg.empty() && options.sample_metadata) {
            auto sample = options.sample_metadata(i);
            validate_sample(sample);
            rows.observation["sample"] = std::move(sample);
        }
        writer.append(rows, jpeg);
    }
    auto document = manifest(tape, options, renderer, options.recorded_jpeg ? "recorded" : "rerendered",
                             tape.lockstep() ? "lockstep" : "player", writer.samples_hash);
    writer.finish(tape, document);
    result.finish();
    return document;
}

namespace {
// Source episodes are canonical writer output. Compare expected rows instead
// of trusting paths, timestamps or controls read from an arbitrary JSON line.
void match(std::istream& stream, const Json& expected) {
    auto line = expected.dump() + "\n";
    std::string actual(line.size(), '\0');
    require(stream.read(actual.data(), actual.size()) && actual == line, "Episode row or JPEG mismatch");
}

Json match_observation(std::istream& stream, Json& expected) {
    // Unsampled steps have no external metadata. Verify the entire canonical
    // row directly, as for evaluator rows, without building a second JSON tree.
    if (expected.at("image").is_null()) {
        match(stream, expected);
        return nullptr;
    }
    // The optional sample comes from the live recorder. Limit its input
    // before parsing and validate its narrow shape before exposing it.
    std::array<char,4096> line;
    stream.getline(line.data(), line.size());
    require(stream && !stream.eof(), "Missing or oversized observation");
    std::string text(line.data(), stream.gcount()-1);
    auto sample = metadata(text).at("sample");
    validate_sample(sample);
    expected["sample"] = sample;
    require(expected.dump() == text, "Observation or JPEG mismatch");
    return sample;
}

std::pair<EpisodeOptions,std::uint32_t> read_options(const fs::path& root, const Tape& tape,
                                                   const Renderer& renderer) {
    auto bytes = read_recording_file<std::string>(root/"manifest.json", 16384);
    auto doc = metadata(bytes);
    EpisodeOptions options;
    auto index = [&](const char* key) {
        require(doc.at(key).is_number_unsigned(), "Expected integer episode option");
        return static_cast<std::size_t>(number(doc, key, 0, Tape::max_steps));
    };
    options.first = index("first");
    options.steps = index("steps");
    options.stride = index("stride");
    options.image = image_request(doc);
    options.capture = doc.at("capture");
    validate(options, tape.size());
    std::string source = doc.at("imageSource").get<std::string>();
    require(source == "recorded" || source == "rerendered", "Expected a source episode");
    require(doc.at("samplesHash").is_number_unsigned(), "Invalid sample checksum");
    auto hash = doc.at("samplesHash").get<std::uint32_t>();
    // Original PiCar episodes predate detailed surfaces. Verify their exact
    // manifest before selecting that renderer. Never infer it by trying
    // different renderings until one happens to match the cut image.
    const bool original = !tape.lockstep() && options.image.rendering == Rendering::picar && !doc.contains("surfaceVersion");
    auto expected = manifest(tape, options, renderer, source, tape.lockstep() ? "lockstep" : "player", hash, original)
                    .dump(2) + "\n";
    require(bytes == expected, "Episode manifest mismatch");
    if (original) options.image.rendering = Rendering::picar_v1;
    return {options, hash};
}

struct State {
    World world;
    Tape tape;
    void advance(Input input) {
        world.input = input;
        world.step();
        tape.append(world);
    }
};

struct Cut {
    State prefix;
    Bytes jpeg;
    Input proposal;
    Json sample;
};

Cut restore(const fs::path& root, const Tape& tape, const EpisodeOptions& options,
            std::size_t cut, const Catalog& assets, std::uint32_t expected_hash) {
    require(cut >= options.first && cut < options.first + options.steps &&
            (cut-options.first) % options.stride == 0, "Cut requires a sampled decision");
    require(fs::is_directory(fs::symlink_status(root/"images")), "Missing or linked image directory");
    recording_size(root/"observations.jsonl", 4096 * options.steps);
    recording_size(root/"evaluator.jsonl", 4096 * options.steps);
    std::ifstream observations(root/"observations.jsonl", std::ios::binary);
    std::ifstream evaluator(root/"evaluator.jsonl", std::ios::binary);
    State state{World(tape.configuration(), assets), Tape(tape.configuration())};
    std::optional<Cut> saved;
    std::size_t remaining = max_images_bytes;
    std::uint32_t hash = recording_offset;
    for (std::size_t i = 0; i < tape.size(); ++i) {
        auto command = tape.input_at(i);
        if (i < options.first || i >= options.first + options.steps) {
            state.advance(command);
            continue;
        }
        const bool sample_frame = (i-options.first) % options.stride == 0;
        Before before(state.world,sample_frame);
        Bytes jpeg;
        if (sample_frame) {
            jpeg = read_recording_file<Bytes>(root/episode_image(i), std::min(remaining, max_jpeg));
            remaining -= jpeg.size();
        }
        // Copy the full World before the proposed command. Finish validating
        // the original future independently, including uncaptured steps.
        if (i == cut) saved.emplace(Cut{state, jpeg, command, nullptr});
        state.advance(command);
        Rows expected(before, state.world, jpeg);
        auto sample = match_observation(observations, expected.observation);
        if (!jpeg.empty()) hash = recording_checksum(sample.dump(), recording_checksum(jpeg, hash));
        if (i == cut) saved->sample = sample;
        match(evaluator, expected.evaluator);
    }
    require(observations.peek() == EOF && evaluator.peek() == EOF && !observations.bad() && !evaluator.bad(),
            "Unexpected episode rows");
    require(hash == expected_hash, "Recorded image or timing mismatch");
    require(state.tape.evaluator() == tape.evaluator(), "Episode tape failed verification");
    return std::move(saved.value());
}

void validate(const TrialController& controller) {
    require(controller.decide && !controller.name.empty() && controller.name.size() <= 64 &&
            controller.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")
                == std::string::npos, "Invalid trial controller");
}

struct Branch {
    State state;
    Writer writer;
    TrialController controller;
    Input proposal;
    Vec start;
    double path_length = 0;
    std::size_t contacts = 0;
    std::uint64_t total_us = 0, max_us = 0;
    Json first_decision;

    Branch(const Cut& cut, const fs::path& output, TrialController policy)
        : state(cut.prefix), writer(output), controller(std::move(policy)),
          proposal(cut.proposal), start(state.world.pose.position) {}

    void decide(const Bytes& jpeg, const Bytes& rgb, const ImageRequest& image, const Json& sample = nullptr) {
        const auto& world = state.world;
        Before before(world);
        auto timing = sample;
        if (timing.is_object()) timing.erase("playerView");
        const TrialObservation evidence{before.step,before.time,before.dt,before.command,before.applied,
                                        proposal,image.width,image.height,jpeg,rgb,std::move(timing)};
        auto begin = monotonic_us();
        auto result = controller.decide(evidence);
        auto elapsed = monotonic_us() - begin;
        total_us += elapsed;
        max_us = std::max(max_us, elapsed);
        const auto& next = result.command;
        require(!(next.forward && next.reverse) && std::abs(next.steering) <= 1 &&
                next.throttle >= 0 && next.throttle <= 1, "Controller returned invalid command");
        require(!result.reason.empty() && result.reason.size() <= 256, "Invalid decision reason");
        state.advance(next);
        Rows rows(before, world, jpeg);
        rows.observation.update({{"sample",evidence.sample},{"proposal",recorded_input(proposal)},
                                 {"decisionUs",elapsed},{"reason",result.reason}});
        if (first_decision.is_null()) first_decision = rows.observation;
        writer.append(rows, jpeg);
        proposal = next; // hold this choice, never consult future player inputs
        contacts += world.last_step.contact_limited;
        path_length += std::hypot(world.pose.position.x-before.start.position.x,
                                  world.pose.position.z-before.start.position.z);
    }

    Json finish(const EpisodeOptions& options, const Renderer& renderer) {
        const auto& world = state.world;
        verify(state.tape, world.assets);
        writer.finish(state.tape, manifest(state.tape, options, renderer, "feedback", controller.name, writer.samples_hash));
        return {{"controller",controller.name},{"firstDecision",first_decision},
                {"contactLimitedSteps",contacts},{"pathLength",path_length},{"finalPose",vehicle_pose_json(world.pose)},
                {"displacement",std::hypot(world.pose.position.x-start.x, world.pose.position.z-start.z)},
                {"meanDecisionUs",double(total_us)/options.steps},{"maxDecisionUs",max_us}};
    }
};

} // namespace

Json fork_episode(const fs::path& episode, const fs::path& output, std::size_t cut, std::size_t steps,
                  Catalog assets, const Renderer& renderer, TrialController a, TrialController b) {
    require(assets && steps >= 1 && steps <= 600 && cut <= Tape::max_steps-steps, "Invalid trial horizon or catalog");
    validate(a);
    validate(b);
    require(fs::is_directory(fs::symlink_status(episode)), "Expected a source episode directory");
    recording_size(episode/"tape.json", 16 * max_jpeg);
    auto tape = Tape::load(episode/"tape.json");
    auto [options, hash] = read_options(episode, tape, renderer);
    auto saved = restore(episode, tape, options, cut, assets, hash);
    auto& image = options.image;
    // A verified motion trace cannot detect a different asset catalog,
    // lighting implementation or JPEG codec. Check one camera sample before
    // switching from recorded to simulated feedback, then use the saved bytes.
    require(render_jpeg(saved.prefix.world,renderer,image) == saved.jpeg,
            "Cut image differs from this build. Check the renderer, assets and JPEG settings");
    auto rgb = decode(saved.jpeg, image);
    Before before(saved.prefix.world);
    auto common = before.context(saved.jpeg, saved.sample);
    auto source_capture = std::exchange(options.capture, Json(nullptr));
    common.update({{"proposal",recorded_input(saved.proposal)},{"image","a/" + episode_image(cut)}});
    options.first = cut;
    options.steps = steps;
    options.stride = 1;
    RecordingOutput result(output);
    Branch left(saved, result.directory()/"a", std::move(a)), right(saved, result.directory()/"b", std::move(b));
    Separation separation;
    std::size_t different_actions = 0, different_images = 0;
    for (std::size_t i = 0; i < steps; ++i) {
        if (i == 0) {
            left.decide(saved.jpeg, rgb, image, saved.sample);
            right.decide(saved.jpeg, rgb, image, saved.sample);
        } else {
            auto jpeg_a = render_jpeg(left.state.world, renderer, image);
            auto jpeg_b = render_jpeg(right.state.world, renderer, image);
            different_images += jpeg_a != jpeg_b;
            left.decide(jpeg_a, decode(jpeg_a, image), image);
            right.decide(jpeg_b, decode(jpeg_b, image), image);
        }
        different_actions += recorded_input(left.state.world.input) != recorded_input(right.state.world.input);
        separation.measure(left.state.world.pose.position, right.state.world.pose.position);
    }
    Json report = {{"schemaVersion",1},{"classification","non-sensor"},{"kind","fork"},{"verified",true},
                   {"cut",cut},{"steps",steps},{"common",common},{"durationSeconds",steps*before.dt},
                   {"sourceCapture",source_capture},{"sourceTrace32",tape.evaluator().at("trace32")},{"cutPose",vehicle_pose_json(before.start)},
                   {"movingAtCut",saved.prefix.world.last_step.signed_distance != 0},
                   {"a",left.finish(options, renderer)},{"b",right.finish(options, renderer)},
                   {"differentCommands",different_actions},{"differentImages",different_images},
                   {"separation",{{"final",separation.current},{"max",separation.peak},{"rms",separation.rms()}}}};
    write_manifest(result.directory(), report);
    result.finish();
    return report;
}

namespace {
// Both probes examine the lower view in camera coordinates. Positive
// steering is left for forward motion. No map, pose or depth is available.
TrialDecision steer(const TrialObservation& view, double left, double right, const char* metric) {
    double imbalance = (right-left)/(right+left+1.);
    auto input = view.proposal;
    double target = std::clamp(2.*imbalance,-1.,1.);
    if (input.reverse) target = -target;
    input.steering = .25*input.steering + .75*target;
    std::string reason = std::string(metric) + " L=" + std::to_string(std::lround(left)) +
                         " R=" + std::to_string(std::lround(right)) +
                         (target > 0 ? ", bias left" : target < 0 ? ", bias right" : ", center");
    return {input, reason};
}

void check_rgb(const TrialObservation& view) {
    require(view.width >= 80 && view.width <= 640 && view.height >= 60 && view.height <= 480 &&
            view.rgb.size() == std::size_t(view.width*view.height*3), "Expected packed front RGB");
}

int channel(const TrialObservation& view, int x, int y, int component) {
    return view.rgb[(y*view.width+x)*3+component];
}
}

TrialController edge_controller() {
    return {"edge", [](const TrialObservation& view) {
        check_rgb(view);
        double cost[2]{};
        for (int y = view.height/2; y < 9*view.height/10; y += 2)
            for (int x = 2; x < view.width-2; x += 2) {
                int gradient = std::abs(channel(view,x-2,y,1)-channel(view,x+2,y,1));
                cost[x >= view.width/2] += std::max(0, gradient-12);
            }
        return steer(view, cost[0], cost[1], "edge energy");
    }};
}

TrialController color_controller() {
    return {"color", [](const TrialObservation& view) {
        check_rgb(view);
        std::array<int,3> floor{};
        int samples = 0;
        for (int y = 9*view.height/10; y < view.height; ++y)
            for (int x = 2*view.width/5; x < 3*view.width/5; ++x) {
                for (int c = 0; c < 3; ++c) floor[c] += channel(view,x,y,c);
                ++samples;
            }
        double cost[2]{};
        for (int y = view.height/2; y < 9*view.height/10; y += 2)
            for (int x = 0; x < view.width; x += 2)
                for (int c = 0; c < 3; ++c)
                    cost[x >= view.width/2] += std::abs(channel(view,x,y,c)-floor[c]/samples);
        return steer(view, cost[0], cost[1], "floor color distance");
    }};
}

}
