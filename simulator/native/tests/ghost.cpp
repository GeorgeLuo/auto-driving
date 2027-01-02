#include "lab/ghost.hpp"
#include "lab/images.hpp"
#include "lab/tape.hpp"
#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
using Catalog = std::shared_ptr<const AssetCatalog>;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class Buffer>
void write(const fs::path& path, const Buffer& bytes) {
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
    file.close();
    check(file.good(),"Test file write failed");
}
std::string read(const fs::path& path) {
    std::ifstream file(path,std::ios::binary);
    return {std::istreambuf_iterator<char>(file),{}};
}
std::vector<Json> rows(const fs::path& path) {
    std::vector<Json> result;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file,line)) result.push_back(Json::parse(line));
    return result;
}

struct Request { int ms; double steering, throttle; };
constexpr double actual_speed = 3.17, actual_acceleration = 6.42;

// Make independent inputs, measurements and JPEGs without using Ghost's
// command conversion, time alignment, pose format or fitting implementation.
void fixture(const fs::path& root, Json map, const Catalog& assets, const Renderer& renderer, bool automa) {
    auto id = automa ? "drive-b" : "drive-a";
    std::int64_t start = automa ? 1736789010000LL : 1736789000000LL;
    std::vector<int> times = {0,37,72,116,159,218,313,432,541,662,735,875,960,1072,1211,
                              1480,1628,1783,1942,2093,2230,2478,2666,2887,3094,3226,3481,3699,3921,4118};
    std::vector<Request> commands;
    if (automa) {
        for (std::size_t i = 0; i < times.size(); ++i) {
            int ms = times[i];
            commands.push_back({ms+(i%2 ? 11 : 17), ms < 1200 ? .19 : -.32,
                                ms < 1700 ? .64 : ms < 2200 ? 0. : -.58});
        }
    } else {
        commands = {{0,0,.96},{257,-.08,.99},{272,0,.2},{279,.03,.86},{1330,0,0},
                    {1794,-.09,.78},{2902,0,-.63},{3389,0,-.84},{4118,0,1}};
    }
    Json header = {{"run_id",id}}, labels = {{"run_id",id},{"source","synthetic-reference"},{"poses",Json::array()}};
    if (automa) {
        header.update({{"schema","automa_recording_manifest"},{"host_name","picar"},{"entries","manifest.jsonl"}});
    } else {
        header.update({{"schema","piracer-ghost-v1"},{"frames",Json::array()},{"commands",Json::array()}});
        for (auto& cmd : commands)
            header["commands"].push_back({{"timestamp_ms",start+cmd.ms},{"steering",cmd.steering},{"throttle",cmd.throttle}});
    }

    fs::create_directories(root/"frames");
    map["fidelity"] = {{"driveModel","rc"},{"rc",{{"fullSpeed",actual_speed},{"acceleration",actual_acceleration}}}};
    World truth(map,assets);
    std::string entries;
    for (std::size_t i = 0; i < times.size(); ++i) {
        auto time = start+times[i];
        while ((truth.frame+1)*10 <= std::uint64_t(times[i])) {
            Request held{0,0,0};
            for (auto& cmd : commands)
                if (cmd.ms <= int(truth.frame)*10) held = cmd;
            truth.input = {held.throttle>0,held.throttle<0,-held.steering,std::abs(held.throttle)};
            truth.step();
        }
        auto frame = "sample-"+std::to_string(i);
        auto path = "frames/"+frame+(automa ? "_front_camera.jpeg" : ".jpg");
        Json row = {{"timestamp_ms",time},{"image_path",path}};
        if (automa) {
            auto cmd = commands[i];
            // Feedback is deliberately different from the authorized request.
            Json application = {{"applied",false},{"steering",-.9},{"throttle",0}};
            row.update({{"host_name","picar"},{"run_id",id},{"frame_id",frame},{"frame_index",i},
                        {"generation_id","base"},{"completed_at_ms",start+cmd.ms},{"status","ok"},{"error",nullptr},
                        {"application",application},{"control",{{"steering",cmd.steering},{"throttle",cmd.throttle},
                                                               {"applied",false},{"application",application}}}});
            entries += row.dump()+"\n";
        } else {
            if (i%5 != 0) row["image_path"] = nullptr;
            header["frames"].push_back(row);
        }
        if (!row["image_path"].is_null()) {
            auto request = automa ? ImageRequest{160,120,.8} : ImageRequest{640,360,.85};
            write(root/path,render_jpeg(truth,renderer,request));
        }
        if (i%4 != 1) {
            auto dir = truth.pose.direction;
            double angle = std::atan2(dir.z,dir.x);
            if (i == 0) angle += 2*pi;
            labels["poses"].push_back({{"timestamp_ms",time},{"x",truth.pose.position.x},
                                      {"z",truth.pose.position.z},{"heading_radians",angle}});
        }
    }
    write(root/"manifest.json",header.dump());
    write(root/"motion.json",labels.dump());
    if (automa) write(root/"manifest.jsonl",entries);
}

struct CountViews : Renderer {
    const Renderer& renderer;
    mutable int calls = 0;
    explicit CountViews(const Renderer& renderer) : renderer(renderer) {}
    std::string_view id() const override { return renderer.id(); }
    LinearRgbImage render(const std::shared_ptr<const Map>& scene, const CameraPose& camera,
                          ImageSize size) const override {
        ++calls;
        return renderer.render(scene,camera,size);
    }
};

void run(const fs::path& root, Json map, const Catalog& assets, const Renderer& renderer) {
    map["spawn"] = {{"x",0},{"z",0},{"headingRadians",0}};
    map["fps"] = 100;
    map["map"] = {{"columns",24},{"rows",20},{"obstacles",Json::array()}};
    auto& obstacles = map["map"]["obstacles"];
    for (int i = 0; i < 3; ++i)
        obstacles.push_back({{"id","marker-"+std::to_string(i)},{"x",6+i},{"z",2*i-2},
                             {"width",.8},{"depth",1.2},{"height",.6+i*.4},
                             {"rotationRadians",.28*i},{"boundary",false}});
    write(root/"map.json",map.dump());
    auto a = root/"train", b = root/"heldout", out = root/"fit";
    fixture(a,map,assets,renderer,false);
    fixture(b,map,assets,renderer,true);
    auto report = run_ghost(map,b,out,assets,renderer,a);
    check(report == read_json(out/"summary.json"),"Summary mismatch");
    auto& evaluation = report.at("evaluation");
    auto& before = evaluation.at("before");
    auto& after = evaluation.at("after");
    auto& rc = after.at("rc");
    std::cout << "Recovered " << rc << " in " << report["training"]["evaluations"] << " evaluations\n"
              << "Position RMSE " << before["position_rmse"] << " -> " << after["position_rmse"]
              << ", RGB MAE " << before["rgb_mae"] << " -> " << after["rgb_mae"] << '\n';
    check(std::abs(rc.at("fullSpeed").get<double>()-actual_speed)<1e-6 &&
          std::abs(rc.at("acceleration").get<double>()-actual_acceleration)<1e-6,"Wrong fitted RC");
    check(after.at("position_rmse") < 1e-7 && before.at("position_rmse") > .1 &&
          after.at("heading_rmse_rad") < 1e-7 && after.at("rgb_mae") < .01 &&
          before.at("rgb_mae") > 1, "Missing held-out improvement");
    check(report["training"]["objective_poses"] == 21 && evaluation["coverage"]["poses"] == 22 &&
          evaluation["coverage"]["missing_poses"] == 8 && evaluation["coverage"]["scored_poses"] == 21 &&
          evaluation["coverage"]["unused_requests"] == 1,
          "Incorrect coverage");
    auto frames = rows(out/"frames.jsonl");
    check(frames.size() == 30 && frames[0]["step"] == 0 && frames[0]["last_step_request"].is_null() &&
          frames[1]["measured"].is_null() && frames[1]["after"]["position_error"].is_null() &&
          frames[1]["elapsed_ms"] == 37 && frames[1]["step"] == 3 && frames[1]["residual_ms"] == 7 &&
          frames[1]["last_step_request"] == 0 && frames[1]["after"]["servo_right"] > 0 &&
          frames[29]["after"]["speed"] < 0,"Frame alignment or signed controls");
    auto requests = rows(out/"requests.jsonl");
    check(requests.size() == 30 && requests[0]["start_step"] == 2 && requests[0]["end_step"] == 5 &&
          requests.back()["start_step"] == 411,"Request interval alignment");
    auto tape = Tape::load(out/"after.tape.json");
    check(tape.size() == 411 && tape.input_at(1).throttle == 0 && tape.input_at(2).steering == -.19 &&
          tape.input_at(2).throttle == .64 && tape.input_at(400).reverse &&
          tape.configuration() == read_json(out/"fitted-map.json") &&
          replay(tape,assets).at("verified") == true,"Replaying exported tape failed");
    auto bytes = read(out/"images/12.jpg");
    decode_jpeg({bytes.begin(),bytes.end()},{480,120});
    check(read(out/"index.html").find("images/12.jpg") != std::string::npos,"Missing paired gallery");

    // Removing every evaluation label must not change training, playback or any pixels.
    fs::rename(b/"motion.json",root/"saved.json");
    auto blind = run_ghost(map,b,root/"blind",assets,renderer,a);
    auto& no_truth = blind["evaluation"];
    check(blind["training"] == report["training"] && no_truth["coverage"]["motion"] == "no-motion-ground-truth" &&
          no_truth["coverage"]["missing_poses"] == 30 && no_truth["before"]["position_rmse"].is_null() &&
          no_truth["after"]["heading_rmse_rad"].is_null() && no_truth["after"]["rgb_mae"] == after["rgb_mae"] &&
          read(root/"blind/after.tape.json") == read(out/"after.tape.json") &&
          read(root/"blind/images/12.jpg") == bytes,"Evaluation labels leaked into playback or fit");
    fs::rename(root/"saved.json",b/"motion.json");
    auto delayed = map;
    delayed["fidelity"]["startupLagMs"] = 5000;
    CountViews views(renderer);
    run_ghost(delayed,b,root/"delayed",assets,views);
    auto still = rows(root/"delayed/frames.jsonl");
    check(views.calls == 1 && still.size() == 30 && still.back()["step"] == 411 &&
          still[0]["before"]["rgb_mae"] == 0 && still[20]["before"]["rgb_mae"] > 1,
          "Stationary camera must score every distinct reference against the same rendered view");

    auto compare = run_ghost(map,a,root/"compare",assets,renderer);
    auto& single = compare["evaluation"];
    check(compare["training"].is_null() && single["after"].is_null() &&
          single["coverage"]["missing_images"] == 24 && single["coverage"]["unused_requests"] == 2 &&
          single["comparison_width"] == 320 && single["comparison_height"] == 180,
          "Sparse image or unused request coverage");
    auto sparse = rows(root/"compare/frames.jsonl");
    check(sparse[1]["image"].is_null() && sparse[1]["before"]["rgb_mae"].is_null() &&
          !fs::exists(root/"compare/images/1.jpg"),"Missing JPEG scored");
    auto stepped = Tape::load(root/"compare/before.tape.json");
    check(stepped.input_at(25).steering == 0 && stepped.input_at(26).steering == .08 &&
          stepped.input_at(28).throttle == .86 && stepped.input_at(133).throttle == 0,"Subtick hold");

    auto reject = [&](const fs::path& train, const fs::path& test, const fs::path& dest = {}) {
        auto path = dest.empty() ? root/"invalid" : dest;
        bool failed = false;
        try { run_ghost(map,test,path,assets,renderer,train); }
        catch (const std::exception&) { failed = true; }
        check(failed && (!dest.empty() || !fs::exists(path)), "Accepted invalid split or published partial output");
    };
    reject(a,a);
    reject(a,b,out);
    check(read_json(out/"summary.json") == report,"Existing results overwritten");
    auto actual_a = read_json(a/"motion.json"), actual_b = read_json(b/"motion.json");
    // Deterministic nonzero measurement errors. Check the residual survives.
    for (auto path : {a/"motion.json",b/"motion.json"}) {
        auto labels = read_json(path);
        double k = 0;
        for (auto& pose : labels["poses"]) {
            pose["x"] = pose["x"].get<double>() + .015*std::sin(k*3.3);
            pose["z"] = pose["z"].get<double>() + .015*std::cos(k*1.3);
            pose["heading_radians"] = pose["heading_radians"].get<double>() + .005*std::sin(k*.23);
            ++k;
        }
        write(path,labels.dump());
    }
    auto noisy = run_ghost(map,b,root/"noisy",assets,renderer,a);
    auto& estimate = noisy["evaluation"]["after"];
    check(estimate.at("position_rmse") > .01 && estimate.at("position_rmse") < .02 &&
          std::abs(estimate.at("rc").at("fullSpeed").get<double>()-actual_speed) < .02 &&
          std::abs(estimate.at("rc").at("acceleration").get<double>()-actual_acceleration) < .05,
          "Fit lost measurement residuals");
    write(a/"motion.json",actual_a.dump());
    auto copied = actual_a;
    copied["run_id"] = actual_b.at("run_id");
    for (auto& pose : copied["poses"]) pose["timestamp_ms"] = pose.at("timestamp_ms").get<std::int64_t>()+10000;
    write(b/"motion.json",copied.dump());
    reject(a,b);
    auto spawn_only = actual_b;
    spawn_only["poses"] = Json::array({actual_b.at("poses")[0]});
    write(b/"motion.json",spawn_only.dump());
    auto origin = run_ghost(map,b,root/"origin",assets,renderer);
    check(origin["evaluation"]["coverage"]["scored_poses"] == 0 &&
          origin["evaluation"]["before"]["position_rmse"].is_null(),"Spawn alone scored as motion");
    write(b/"motion.json",actual_b.dump());

    auto header = read_json(a/"manifest.json");
    auto bad_header = [&](Json invalid) {
        write(a/"manifest.json",invalid.dump());
        reject(a,b);
        write(a/"manifest.json",header.dump());
    };
    write(a/"manifest.json",std::string("{\"run_id\":\"duplicated\",")+header.dump().substr(1));
    reject(a,b);
    write(a/"manifest.json",header.dump());
    auto invalid = header;
    invalid["frames"][2]["timestamp_ms"] = invalid["frames"][1]["timestamp_ms"];
    bad_header(invalid);
    invalid = header;
    invalid["commands"][1]["steering"] = 1.01;
    bad_header(invalid);
    invalid = header;
    invalid["frames"][0]["image_path"] = "frames/../map.jpg";
    bad_header(invalid);
    invalid = header;
    invalid["commands"].erase(invalid["commands"].begin()+4,invalid["commands"].end());
    bad_header(invalid);
    invalid = header;
    invalid["commands"][2]["timestamp_ms"] = invalid["commands"][1]["timestamp_ms"];
    bad_header(invalid);
    invalid = header;
    invalid["commands"][1]["throttle"] = false;
    bad_header(invalid);
    invalid = header;
    invalid["frames"][1]["image_path"] = invalid["frames"][0]["image_path"];
    bad_header(invalid);
    invalid = header;
    for (auto& cmd : invalid["commands"]) cmd["throttle"] = 0;
    bad_header(invalid);

    fs::remove(a/"motion.json");
    reject(a,b);
    invalid = actual_a;
    invalid["poses"][1]["timestamp_ms"] = invalid["poses"][0]["timestamp_ms"];
    write(a/"motion.json",invalid.dump());
    reject(a,b);
    write(a/"motion.json",actual_a.dump());
    auto manifest = read(b/"manifest.jsonl");
    write(b/"manifest.jsonl",manifest.substr(0,manifest.size()-1));
    reject(a,b);
    write(b/"manifest.jsonl",manifest+"\n");
    reject(a,b);
    write(b/"manifest.jsonl",manifest);
    auto use_receipts = [&](const char* folder) {
        return run_ghost(map,b,root/folder,assets,renderer,{},AutomaCommands::piracer_receipts);
    };
    auto reject_receipts = [&] {
        bool rejected = false;
        try { use_receipts("invalid"); } catch (const std::exception&) { rejected = true; }
        check(rejected && !fs::exists(root/"invalid"),"Accepted missing or inconsistent drive receipts");
    };
    check(evaluation["coverage"]["command_source"] == "host-requests","Request attribution");
    reject_receipts(); // observe-only
    auto delivered = rows(b/"manifest.jsonl");
    std::string confirmed;
    for (auto& row : delivered) {
        auto sent = row.at("completed_at_ms").get<std::int64_t>()+12;
        row["application"]["applied"] = true;
        auto& control = row["control"];
        control["applied"] = true;
        control["application"] = {{"applied",true},{"error",nullptr},{"delivered_at_ms",sent+2},
            {"receipt",{{"boundary","donkey_http_input"},{"angle",-.5},{"throttle",-.3},{"sent_at_ms",sent}}}};
        confirmed += row.dump()+"\n";
    }
    write(b/"manifest.jsonl",confirmed);
    auto seen = use_receipts("receipts");
    auto applied = rows(root/"receipts/requests.jsonl").at(0);
    check(seen["evaluation"]["coverage"]["command_source"] == "piracer-receipts" &&
          applied["elapsed_ms"] == 29 && applied["start_step"] == 3 &&
          applied["steering"] == -.5 && applied["throttle"] == -.3,"PiRacer receipt timing and signs");
    auto name = confirmed.find("donkey_http_input");
    confirmed.replace(name,17,"chase_ws_input");
    write(b/"manifest.jsonl",confirmed);
    reject_receipts();
    write(b/"manifest.jsonl",manifest);
    auto jpeg = b/"frames/sample-8_front_camera.jpeg";
    auto original = read(jpeg);
    write(jpeg,original.substr(0,original.size()-1));
    reject(a,b);
    write(jpeg,original);
    // Give the second drive a distinct ID but move its entire time range
    // into the first drive's final second.
    auto overlap = rows(b/"manifest.jsonl");
    std::string changed;
    for (auto& row : overlap) {
        for (auto key : {"timestamp_ms","completed_at_ms"})
            row[key] = row[key].get<std::int64_t>()-6000;
        changed += row.dump()+"\n";
    }
    fs::rename(b/"motion.json",root/"saved.json");
    write(b/"manifest.jsonl",changed);
    reject(a,b);
    write(b/"manifest.jsonl",manifest);
    fs::rename(root/"saved.json",b/"motion.json");
    // A renamed and re-timestamped copy still shares image content.
    auto copy = root/"copy";
    fs::copy(a,copy,fs::copy_options::recursive);
    fs::remove(copy/"motion.json");
    invalid = header;
    invalid["run_id"] = "shifted";
    for (auto key : {"commands","frames"})
        for (auto& row : invalid[key]) row["timestamp_ms"] = row["timestamp_ms"].get<std::int64_t>()+20000;
    write(copy/"manifest.json",invalid.dump());
    reject(a,copy);
    fs::remove_all(copy);
}

struct Temp {
    fs::path root;
    bool keep;
    ~Temp() {
        std::error_code ignored;
        if (!keep) fs::remove_all(root,ignored);
    }
};
}

int main(int argc, char** argv) {
    try {
        check(argc == 3 || argc == 4,"Expected map, assets and optional fresh test directory");
        auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        auto renderer = make_renderer("software",1);
        auto root = argc == 4 ? fs::path(argv[3]) : fs::temp_directory_path()/("ghost-test-"+new_epoch());
        check(fs::create_directory(root),"Expected a new test directory");
        Temp scratch{root,argc == 4};
        run(root,read_json(argv[1]),assets,*renderer);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
