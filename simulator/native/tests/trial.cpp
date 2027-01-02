#include "lab/trial.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
using Assets = std::shared_ptr<const AssetCatalog>;
using Bytes = std::vector<unsigned char>;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

template<class F>
void rejects(F action, const std::string& label) {
    try { action(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error("Expected rejection: " + label);
}

struct Cleanup {
    fs::path path = fs::temp_directory_path() / ("trial-test-" + new_epoch());
    Cleanup() { check(fs::create_directory(path), "Could not create scratch directory"); }
    ~Cleanup() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

Bytes read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    check(bool(file), "Missing trial output");
    return {std::istreambuf_iterator<char>(file), {}};
}

std::vector<Json> lines(const fs::path& path) {
    std::ifstream file(path);
    std::string line;
    std::vector<Json> result;
    while (std::getline(file, line)) result.push_back(Json::parse(line));
    return result;
}

Json control(Input input) {
    return {{"forward",input.forward},{"reverse",input.reverse},
            {"steering",input.steering},{"throttle",input.throttle}};
}

struct CountRenders : Renderer {
    const std::unique_ptr<Renderer> renderer = make_renderer("software", 1);
    mutable int count = 0;
    std::string_view id() const override { return renderer->id(); }
    LinearRgbImage render(const std::shared_ptr<const Map>& scene, const CameraPose& camera,
                          ImageSize size) const override {
        ++count;
        return renderer->render(scene, camera, size);
    }
};

Tape record(const Json& doc, const Assets& assets) {
    World world(doc, assets);
    Tape tape(doc);
    for (int i = 0; i < 40; ++i) {
        world.input = i < 18 ? Input{true,false,.4,.8} :
                      i == 18 ? Input{true,false,-.68,.94} : Input{false,true,.2,.32};
        world.step();
        tape.append(world);
    }
    return tape;
}

void ideal_tail(const fs::path& root, const Json& config, const Assets& assets, CountRenders& renderer) {
    // Keep the last sampled interval from an ordinary tape. Continue
    // beyond the original drive without reading any more player actions.
    auto tape = record(config, assets);
    EpisodeOptions options{37,0,2,{80,60,.8}};
    auto source = root/"ideal";
    Json metadata = {{"playerView","front"}};
    options.sample_metadata = [&](std::size_t i) {
        check(i == 37 || i == 39, "Metadata requested between exposures");
        return metadata;
    };
    auto manifest = export_episode(tape, source, assets, renderer, options);
    auto records = lines(source/"observations.jsonl");
    check(manifest.at("steps") == 3 && records.at(1).at("sample").is_null() &&
          records.at(2).at("sample") == metadata, "Sampled tail and metadata gaps");
    auto report = fork_episode(source, root/"tail", 39, 3, assets, renderer, color_controller(), color_controller());
    check(report.at("differentCommands") == 0 && report.at("differentImages") == 0 &&
          report.at("separation").at("max") == 0, "Identical controllers after the last player step");
    check(Tape::load(root/"tail"/"a"/"tape.json").size() == 42, "Extended tape prefix");

    // Even a well-formed sample on an unsampled row must fail before the cut.
    records[1]["sample"] = metadata;
    std::ofstream(source/"observations.jsonl",std::ios::binary)
        << records[0] << '\n' << records[1] << '\n' << records[2] << '\n';
    rejects([&]{ fork_episode(source,root/"bad-gap",39,1,assets,renderer); }, "metadata between exposures");
}

void exercise(const fs::path& root, const Tape& tape, const Assets& assets, CountRenders& renderer) {
    EpisodeOptions opt{2, 27, 4, {96,72,.8}};
    auto episode = root/"player";
    auto m = export_episode(tape, episode, assets, renderer, opt);
    check(m == read_json(episode/"manifest.json") && m.at("imageSource") == "rerendered", "Player manifest");
    check(m.at("verified") == true && renderer.count == 7, "Expected seven sampled pre-step images");
    check(Tape::load(episode/"tape.json").configuration() == tape.configuration(), "World settings");
    auto rows = lines(episode/"observations.jsonl");
    auto labels = lines(episode/"evaluator.jsonl");
    check(rows.size() == 27 && labels.size() == 27, "One joined row per selected transition");
    World reference(tape.configuration(), assets);
    for (std::size_t i = 0; i < 29; ++i) {
        auto cmd = tape.input_at(i);
        if (i >= opt.first) {
            const auto& row = rows.at(i-opt.first);
            const auto& label = labels.at(i-opt.first);
            require_keys(row, {"step","timeSeconds","dtSeconds","previousCommand","previousApplied",
                               "command","applied","reason","decisionUs","image","imageHash","proposal","sample"});
            check(row.at("step") == i && row.at("timeSeconds") == reference.simulation_time &&
                  row.at("dtSeconds") == reference.next_step_interval(), "Time before decision");
            check(row.at("previousCommand") == control(reference.input) &&
                  row.at("previousApplied") == control(reference.applied_input()) &&
                  row.at("command") == control(cmd), "Previous and selected controls");
            check(label.at("classification") == "non-sensor" && label.at("step") == i &&
                  label.at("pose").at("z") == reference.pose.position.z, "Separated pre-step labels");
            if ((i-opt.first) % opt.stride == 0) {
                auto jpeg = render_jpeg(reference, renderer, opt.image);
                check(jpeg == read(episode/row.at("image").get<std::string>()), "Front JPEG alignment");
            } else check(row.at("image").is_null() && row.at("imageHash").is_null(), "Stride gaps");
        }
        reference.input = cmd;
        reference.step();
        if (i >= opt.first)
            check(rows.at(i-opt.first).at("applied") == control(reference.applied_input()) &&
                  labels.at(i-opt.first).at("nextPose").at("x") == reference.pose.position.x,
                  "Control and state after decision");
    }
    check(rows.at(16).at("command") != rows.at(16).at("applied"), "RC response differs from request");

    const auto fork = root/"branches";
    renderer.count = 0;
    auto report = fork_episode(episode, fork, 18, 12, assets, renderer);
    check(report.at("movingAtCut") == true && renderer.count == 23, "One cut check plus feedback after the shared decision");
    check(report.at("differentCommands") > 0 && report.at("differentImages") > 0 &&
          report.at("separation").at("max") > 0, "Distinct camera feedback futures");
    check(report == read_json(fork/"manifest.json"), "Fork summary");
    for (auto side : {"a","b"}) {
        auto dir = fork/side;
        auto branch = Tape::load(dir/"tape.json");
        auto feedback = lines(dir/"observations.jsonl");
        auto truth = lines(dir/"evaluator.jsonl");
        check(feedback.size() == 12 && truth.size() == 12 && branch.size() == 30, "Branch horizon");
        World expected(tape.configuration(), assets);
        for (std::size_t i = 0; i < branch.size(); ++i) {
            auto next = branch.input_at(i);
            if (i < 18) check(control(next) == control(tape.input_at(i)), "Original prefix");
            else {
                const auto& decision = feedback.at(i-18);
                check(decision.at("command") == control(next) && decision.at("step") == i, "Selected action");
                check(decision.at("proposal") == control(i == 18 ? tape.input_at(i) : expected.input),
                      "No use of future commands");
                check(decision.at("decisionUs").is_number_unsigned() && decision.at("reason").is_string(),
                      "Reason and measured time");
                check(read(dir/decision.at("image").get<std::string>()) == render_jpeg(expected, renderer, opt.image),
                      "Branch feedback from its own fresh camera");
            }
            expected.input = next;
            expected.step();
            if (i >= 18) check(feedback.at(i-18).at("applied") == control(expected.applied_input()) &&
                               truth.at(i-18).at("nextPose").at("x") == expected.pose.position.x,
                               "Preserved RC servo and motor state");
        }
        check(read(dir/"images/000018.jpg") == read(episode/"images/000018.jpg"), "Identical cut bytes");
    }
    auto repeat = fork_episode(episode, root/"repeat", 18, 12, assets, renderer);
    check(repeat.at("separation") == report.at("separation"), "Repeatable measurements");
    for (auto side : {"a","b"}) {
        for (auto file : {"evaluator.jsonl","tape.json"})
            check(read(fork/side/file) == read(root/"repeat"/side/file), "Repeatable trajectory");
    }
}

void live_and_custom(const fs::path& root, const Tape& tape, const Assets& assets, CountRenders& renderer) {
    World base(tape.configuration(), assets);
    EpisodeOptions opt{0,2,1,{80,60,.6}};
    std::vector<Bytes> saved;
    for (int i = 0; i < 2; ++i) {
        saved.push_back(render_jpeg(base, renderer, opt.image));
        base.input = tape.input_at(i);
        base.step();
    }
    renderer.count = 0;
    opt.recorded_jpeg = [&](std::size_t index) { return saved.at(index); };
    opt.image.device = Device::pi4;
    opt.capture = {{"device","pi4"},{"requestedHz",30},{"playerView","follow"}};
    opt.sample_metadata = [](std::size_t i) {
        return Json{{"sourceTimeUs",i*16667},{"availableTimeUs",i*16667+832},{"playerView","follow"}};
    };
    auto episode = root/"live";
    auto m = export_episode(tape, episode, assets, renderer, opt);
    check(m.at("imageSource") == "recorded" && renderer.count == 0, "No synthetic capture substitution");
    check(m.at("capture") == opt.capture && m.at("device") == "pi4", "Live capture settings");
    int calls = 0;
    const Json timing = {{"sourceTimeUs",0},{"availableTimeUs",832}};
    TrialController custom{"hold", [&](const TrialObservation& view) {
        ++calls;
        check(view.sample == timing, "Shared live timing without spectator view");
        check(view.step == 0 && view.time_seconds == 0 && !view.previous_applied && !view.previous_command,
              "No history at spawn");
        check(view.jpeg == saved[0] && view.rgb.size() == 80*60*3 && control(view.proposal) == control(tape.input_at(0)),
              "Shared proposal, JPEG and decoded RGB");
        return TrialDecision{view.proposal,"preserve proposal"};
    }};
    auto report = fork_episode(episode, root/"control", 0, 1, assets, renderer, custom, custom);
    check(calls == 2 && renderer.count == 1 && report.at("separation").at("max") == 0,
          "Injectable matched control");
    check(report.at("common").at("sample") == opt.sample_metadata(0) &&
          report.at("sourceCapture") == opt.capture, "Live sample in report");
    for (auto side : {"a","b"}) {
        auto observations = lines(root/"control"/side/"observations.jsonl");
        check(observations.at(0).at("sample") == timing &&
              report.at(side).at("firstDecision").at("sample") == timing,
              "Branch evidence must match the controller timing without playerView");
    }
    auto invalid = root/"invalid";
    auto edited = lines(episode/"observations.jsonl");
    edited[1]["sample"]["availableTimeUs"] = 18400;
    std::ofstream(episode/"observations.jsonl") << edited[0] << '\n' << edited[1] << '\n';
    rejects([&]{ fork_episode(episode, invalid, 0, 1, assets, renderer, custom, custom); }, "altered timing");
    check(calls == 2, "No decisions on corrupt input");
    opt.sample_metadata = [](std::size_t) { return Json{{"pose",10}}; };
    rejects([&]{ export_episode(tape, invalid, assets, renderer, opt); }, "privileged sample metadata");
    opt.sample_metadata = {};

    // A perfectly intact recording from a different camera pipeline must
    // still fail the handoff to rendered feedback before invoking a policy.
    auto mismatched = root/"different-camera";
    auto other = opt.image;
    other.quality = .9;
    auto changed = render_jpeg(World(tape.configuration(),assets),renderer,other);
    opt.recorded_jpeg = [&](std::size_t) { return changed; };
    export_episode(tape,mismatched,assets,renderer,opt);
    rejects([&]{ fork_episode(mismatched,invalid,0,1,assets,renderer,custom,custom); }, "wrong JPEG at cut");
    check(calls == 2 && !fs::exists(invalid), "No controller or output on cut mismatch");

    opt.recorded_jpeg = [](std::size_t) { return Bytes{0xff,0xd8,0xff}; };
    rejects([&]{ export_episode(tape, invalid, assets, renderer, opt); }, "truncated JPEG");
    opt.recorded_jpeg = [&](std::size_t) { return saved.front(); };
    opt.image.width = 100;
    rejects([&]{ export_episode(tape, invalid, assets, renderer, opt); }, "wrong dimensions");
    check(!fs::exists(invalid), "No partial live episode");
}

void camera_response() {
    Bytes rgb(80*60*3);
    const TrialObservation view{0,0,1./60,{},{},{true,false,0,.8},80,60,{},rgb};
    for (auto controller : {edge_controller(),color_controller()}) {
        // Change only the pixels. Bias away from the side containing bars.
        for (int side = 0; side < 2; ++side) {
            std::fill(rgb.begin(),rgb.end(),0);
            for (int y = 30; y < 50; ++y)
                for (int x = 4; x < 36; ++x)
                    if ((x/4)%2) rgb[3*(y*80+40*side+x)+1] = 255;
            auto decision = controller.decide(view);
            check(side ? decision.command.steering > 0 : decision.command.steering < 0,
                  "Camera-dependent decision for " + controller.name);
        }
    }
}

void errors(const fs::path& root, const Tape& tape, const Assets& assets, CountRenders& renderer) {
    auto episode = root/"player", output = root/"bad";
    rejects([&]{ export_episode(tape, episode, assets, renderer); }, "existing destination");
    rejects([&]{ export_episode(tape, output, assets, renderer, {0,1,0}); }, "zero stride");
    rejects([&]{ export_episode(tape, output, assets, renderer, {39,2,1}); }, "selection past end");
    rejects([&]{ fork_episode(episode, output, 17, 1, assets, renderer); }, "unsampled cut");
    rejects([&]{ fork_episode(episode, output, 18, 601, assets, renderer); }, "oversized horizon");
    auto bad = TrialController{"bad", [](const TrialObservation&) {
        return TrialDecision{{true,false,std::numeric_limits<double>::quiet_NaN(),1},"bad"};
    }};
    rejects([&]{ fork_episode(episode, output, 18, 1, assets, renderer, bad); }, "invalid decision");
    for (auto name : {"manifest.json","observations.jsonl","evaluator.jsonl","images/000018.jpg","images/000026.jpg"}) {
        auto path = episode/name;
        auto bytes = read(path);
        std::ofstream(path,std::ios::binary|std::ios::app).put('x');
        rejects([&]{ fork_episode(episode, output, 18, 1, assets, renderer); }, name);
        std::ofstream(path,std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    auto path = episode/"tape.json";
    auto data = read_json(path);
    data["evaluator"]["pathLength"] = 0;
    std::ofstream(path) << data;
    rejects([&]{ fork_episode(episode, output, 18, 1, assets, renderer); }, "unverified tape");
    rejects([&]{ export_episode(Tape::load(path), output, assets, renderer); }, "unverified export");
    check(!fs::exists(output), "No partial failed output");
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 3, "Expected map and assets");
        Cleanup cleanup;
        auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        camera_response();
        CountRenders renderer;
        auto config = read_json(argv[1]);
        ideal_tail(cleanup.path,config,assets,renderer);
        renderer.count = 0;
        config["fidelity"] = {{"driveModel","rc"},{"startupLagMs",50},{"raisedFloor",true}};
        auto tape = record(config, assets);
        exercise(cleanup.path,tape,assets,renderer);
        live_and_custom(cleanup.path,tape,assets,renderer);
        errors(cleanup.path,tape,assets,renderer);
        std::cout << "PASS: episode alignment, moving RC fork, feedback cameras, live bytes and validation\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
