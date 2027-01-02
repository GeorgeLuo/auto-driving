#include "lab/check.hpp"
#include "lab/check_report.hpp"
#include "lab/commands.hpp"
#include "lab/files.hpp"
#include "lab/scene.hpp"
#include "scene/asset_loader.hpp"
#include "sensor/jpeg.hpp"
#include "server/arguments.hpp"
#include "server/renderers.hpp"
#include <csignal>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
constexpr int default_cases = 200, max_cases = 2000;
constexpr std::size_t max_plan_bytes = 1<<20;

constexpr auto check_usage =
    "usage: native-sim-check MAP... [--plan FILE] [--output DIR] [options]\n"
    "       native-sim-check --plan FILE [--output DIR] [options]\n"
    "Load every map, test its starts and take its first front camera images. A plan adds\n"
    "named factors such as light, mounting or motor lag, and can also name the maps.\n"
    "Nothing is saved without --output, which must name a new directory. Starts are\n"
    "checked, routes are not.\n"
    "  --one-at-a-time   change one factor at a time instead of combining all of them\n"
    "  --case NAME       check only this case. Repeat for several\n"
    "  --list            print the case names and stop\n"
    "  --max-cases N     allow up to N cases instead of 200 (at most 2000)\n"
    "  --patch JSON, --width W, --height H, --quality Q, --camera-rendering MODE\n"
    "                    settings for every case, as in native-sim-lockstep\n"
    "Exit status: 0 if every case can be used, 1 if some cannot, 2 if the check did not run.\n";

struct Arguments {
    Plan plan;
    Design design = Design::combinations;
    std::vector<std::string> ids;
    fs::path output;
    int limit = default_cases;
    bool list = false;
};

Plan load_plan(const fs::path& path) {
    // Any readable file will do, including a pipe from a program.
    std::ifstream file(path,std::ios::binary);
    std::string text(max_plan_bytes+1,'\0');
    file.read(text.data(),static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(file.gcount()));
    if (file.bad() || text.empty() || text.size() > max_plan_bytes)
        throw std::invalid_argument("Cannot read a plan of at most 1 MiB from "+path.string());
    try { return read_plan(text,path.parent_path()); }
    catch (const std::exception& error) { throw std::invalid_argument(path.filename().string()+": "+error.what()); }
}

Arguments parse(int argc, char** argv) {
    Arguments args;
    std::vector<Plan::Map> maps;
    Json patch = Json::object(), image = Json::object();
    bool planned = false, one_at_a_time = false;
    std::set<std::string> seen;
    for (int i=1;i<argc;++i) {
        const std::string flag = argv[i];
        if (output_argument(flag)) {
            if (fs::is_directory(flag)) throw std::invalid_argument(flag+" is a directory. Name the map files in it");
            maps.push_back({fs::path(flag).stem().string(),flag});
            continue;
        }
        if (!seen.insert(flag).second && flag != "--patch" && flag != "--case")
            throw std::invalid_argument("Duplicate option: "+flag);
        if (flag == "--list") { args.list = true; continue; }
        if (flag == "--one-at-a-time") { one_at_a_time = true; continue; }
        if (++i == argc || !output_argument(argv[i])) throw std::invalid_argument("Missing value for "+flag);
        const std::string value = argv[i];
        if (flag == "--plan") { args.plan = load_plan(value); planned = true; }
        else if (flag == "--output") args.output = value;
        else if (flag == "--case") args.ids.push_back(value);
        else if (flag == "--max-cases") args.limit = integer_argument(value,1,max_cases);
        else if (flag == "--patch") patch = varied_scene(std::move(patch),recording_json(value,32,100000));
        else if (flag == "--width") image["width"] = integer_argument(value,ImageRequest::min_width,ImageRequest::max_width);
        else if (flag == "--height")
            image["height"] = integer_argument(value,ImageRequest::min_height,ImageRequest::max_height);
        else if (flag == "--quality") image["quality"] = Json::parse(value,nullptr,false);
        else if (flag == "--camera-rendering") image["rendering"] = value;
        else throw std::invalid_argument("Unknown option: "+flag);
    }
    if (!maps.empty() && !args.plan.maps.empty())
        throw std::invalid_argument("Name the maps either in the plan or on the command line");
    if (maps.empty() && !planned) throw std::invalid_argument("Name a map or a plan");
    if (!maps.empty()) args.plan.maps = std::move(maps);
    if (!args.ids.empty() && one_at_a_time)
        throw std::invalid_argument("--case selects cases by name. Drop --one-at-a-time");
    if (args.ids.size() > static_cast<std::size_t>(args.limit))
        throw std::invalid_argument("Too many selections with --case. Limit is "+std::to_string(args.limit));
    if (args.list && !args.output.empty()) throw std::invalid_argument("--list does not check or save anything");
    if (one_at_a_time) args.design = Design::one_at_a_time;
    args.plan.common.push_back({"the command line",{{"patch",std::move(patch)},{"image",std::move(image)}}});
    return args;
}

// Read each map once, so that all of its cases see the same content.
class Maps {
public:
    explicit Maps(const std::vector<Plan::Map>& maps) : maps_(maps), sources_(maps.size()) {}
    struct Source { Json scene; std::string problem; };
    const Source& read(std::size_t index) {
        auto& source = sources_[index];
        if (source) return *source;
        const auto& file = maps_[index].file;
        source.emplace();
        try {
            source->scene = read_scene(file);
        } catch (const std::exception& error) {
            source->problem = error.what();
        }
        return *source;
    }
private:
    const std::vector<Plan::Map>& maps_;
    std::vector<std::optional<Source>> sources_;
};

std::string json_text(const Json& value) {
    // File names and messages can hold bytes that are not UTF-8.
    return value.dump(1,' ',false,Json::error_handler_t::replace)+"\n";
}

// Check one case, and save its map and image if there is a directory for them.
CheckResult check_one(const PlanCase& entry, const std::string& map, const Maps::Source& source,
                      const std::shared_ptr<const AssetCatalog>& assets, const std::shared_ptr<const Renderer>& renderer,
                      const fs::path& directory) {
    auto checked = source.problem.empty() ? check_case(source.scene,entry.patch,entry.image,assets,renderer)
                                          : unreadable_case(source.problem);
    auto& report = checked.report;
    const Json quality = entry.image.quality, rendering = rendering_name(entry.image.rendering);
    Json image = {{"width",entry.image.width},{"height",entry.image.height},{"quality",quality},{"rendering",rendering}};
    if (entry.image.rendering == Rendering::picar) image["surfaceVersion"] = 2;
    report.update({{"id",entry.id},{"map",map},{"levels",entry.levels},{"patch",entry.patch},{"image",image}});
    auto save = [&](const char* key, const std::string& file, const auto& bytes) {
        report[key] = file;
        if (!directory.empty()) write_recording_file(directory/file,bytes);
    };
    if (!checked.scene.is_null()) {
        const auto bytes = json_text(checked.scene);
        save("mapFile","maps/"+entry.id+".json",bytes);
        // Bind the bytes on disk to the exact camera arguments. A client
        // can check this without parsing or reformatting any map numbers.
        Json options = {"--width",std::to_string(entry.image.width),"--height",std::to_string(entry.image.height),
                        "--quality",quality.dump(),"--camera-rendering",rendering};
        report["settingsFnv32"] = recording_checksum(options.dump(),recording_checksum(bytes));
        options.insert(options.begin(),report.at("mapFile"));
        report["lockstep"] = std::move(options);
    }
    if (!checked.image.empty()) save("firstImage","images/"+entry.id+".jpg",checked.image);
    return {entry,std::move(report),std::move(checked.image)};
}

// One line for each case. Cases of one map have a summary below, so their
// codes will do here. Several mistakes in a single map get a line each.
void print(const Json& report, bool compare) {
    std::cout << std::left << std::setw(9) << report.at("status").get<std::string>() << report.at("id").get<std::string>();
    const auto& problems = report.at("problems");
    const bool list = !compare && problems.size() > 1 && report.at("status") == "error";
    const char* separator = list ? "\n  error    " : "  ";
    std::set<std::string> seen;
    for (const auto& problem : problems) {
        const auto text = problem.at(compare ? "code" : "message").get<std::string>();
        if (!seen.insert(text).second) continue;
        std::cout << separator << text;
        if (!list) separator = compare ? ", " : ". ";
    }
    std::cout << std::endl;
}

volatile std::sig_atomic_t interrupted = 0;
void stop_if_interrupted() { if (interrupted) throw std::runtime_error("Interrupted. Nothing was saved"); }

int run(const Arguments& args, const std::vector<PlanCase>& cases, const fs::path& asset_dir) {
    // End through the destructors, so that nothing unfinished stays on disk.
    for (int signal : {SIGINT,SIGTERM}) std::signal(signal,[](int) { interrupted = 1; });
    std::signal(SIGPIPE,SIG_IGN);
    std::optional<RecordingOutput> output;
    fs::path directory;
    if (!args.output.empty()) {
        output.emplace(args.output);
        directory = output->directory();
        for (const char* name : {"images","maps"}) fs::create_directory(directory/name);
    }
    const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(asset_dir));
    const std::shared_ptr<const Renderer> renderer = make_renderer("software");
    std::set<std::size_t> used;
    for (const auto& entry : cases) used.insert(entry.map);
    const bool compare = used.size() < cases.size();

    const auto started = monotonic_us();
    Maps sources(args.plan.maps);
    std::vector<CheckResult> results;
    for (const auto& entry : cases) {
        results.push_back(check_one(entry,args.plan.maps[entry.map].name,sources.read(entry.map),assets,renderer,directory));
        print(results.back().report,compare);
        stop_if_interrupted();
        if (!std::cout && !output) throw std::runtime_error("The output was closed");
    }

    const auto maps = group_by_map(args.plan,results);
    if (compare)
        for (const auto& map : maps) {
            std::cout << '\n' << map.name << "  " << map.summary() << '\n';
            for (const auto& note : map.notes())
                std::cout << (note.failed ? "  error    " : "  warning  ") << note.text << '\n';
        }
    CheckGroup all{""};
    for (const auto& result : results) all.results.push_back(&result);
    std::cout << '\n' << results.size() << (results.size() == 1 ? " case in " : " cases in ") << std::fixed
              << std::setprecision(1) << double(monotonic_us()-started)/1e6 << " s: " << all.summary()
              << ". Starts were checked, routes were not.\n";
    if (output) {
        const auto design = !args.ids.empty() ? "selected"
                          : args.design == Design::combinations ? "combinations" : "one-at-a-time";
        write_recording_file(directory/"report.json",json_text(check_document(args.plan,design,results)));
        int pages = 0;
        draw_overview(check_overview(args.plan,maps),[&](const DecodedImage& page) {
            stop_if_interrupted();
            write_recording_file(directory/("overview-"+std::to_string(++pages)+".jpg"),encode_jpeg(page.rgb,page.size,.9));
        });
        stop_if_interrupted();
        output->finish();
        std::cout << "Saved " << args.output.string() << " with report.json, images, maps and overview-1.jpg"
                  << (pages > 1 ? " to overview-"+std::to_string(pages)+".jpg" : "") << '\n';
    }
    return all.count("error") ? 1 : 0;
}
}

int sim::lab::check_command(int argc, char** argv, const fs::path& asset_dir) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << check_usage;
        return 0;
    }
    if (argc < 2) {
        std::cerr << check_usage;
        return 2;
    }
    try {
        const auto args = parse(argc,argv);
        const auto cases = args.ids.empty() ? plan_cases(args.plan,args.design,args.limit) : plan_cases(args.plan,args.ids);
        if (!args.list) return run(args,cases,asset_dir);
        for (const auto& entry : cases) std::cout << entry.id << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Native simulator check: " << error.what() << '\n';
        return 2;
    }
}
