#include "lab/commands.hpp"
#include "lab/comparison_report.hpp"
#include "lab/files.hpp"
#include "scene/asset_loader.hpp"
#include "sensor/jpeg.hpp"
#include "server/arguments.hpp"
#include <iostream>
#include <optional>
#include <vector>
#include <stdexcept>
#include <string>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;
constexpr std::size_t max_report_bytes = 64*1024*1024;

constexpr auto compare_usage =
    "usage: native-sim-compare DIR\n"
    "Replay the drives that tools/compare.py kept in DIR, measure them and compare the\n"
    "policies from every start. The first time this adds report.json and overview-1.jpg.\n"
    "After that it only verifies them, and never replaces a file.\n"
    "Exit status: 0 if all drives completed, hold as evidence and repeat, 1 if not, 2 if\n"
    "there is no comparison to read.\n";

template<class Bytes>
bool matches(const fs::path& path, const Bytes& expected) {
    if (!fs::is_regular_file(fs::symlink_status(path)) || fs::file_size(path) != expected.size()) return false;
    return read_recording_file<Bytes>(path,max_report_bytes) == expected;
}

bool save_or_verify(const PolicyRuns& runs, const fs::path& directory) {
    const auto text = comparison_document(runs).dump(1,' ',false,Json::error_handler_t::replace)+"\n";
    if (text.size() > max_report_bytes) throw std::length_error("Comparison report is too large");
    const auto report = directory/"report.json";
    const bool verify = fs::exists(fs::symlink_status(report));
    bool same = !verify || matches(report,text);

    // Stage beside the report, then link each finished file exclusively. The
    // report appears last. Never truncate a previous run or follow a .part link.
    std::optional<RecordingOutput> stage;
    std::vector<std::string> names;
    if (!verify) stage.emplace(report);
    const auto output = [&](const std::string& name, const auto& bytes) {
        if (verify) {
            same = same && matches(directory/name,bytes);
        } else {
            if (fs::exists(fs::symlink_status(directory/name)))
                throw std::invalid_argument("Output already exists: "+name);
            write_recording_file(stage->directory()/name,bytes);
            names.push_back(name);
        }
    };
    int pages = 0;
    draw_overview(comparison_overview(runs),[&](const DecodedImage& page) {
        output("overview-"+std::to_string(++pages)+".jpg",encode_jpeg(page.rgb,page.size,.9));
    });
    if (verify) {
        std::cout << (same ? "It agrees with " : "MISMATCH: These results differ from ") << report.string()
                  << (same ? " and the overview\n" : " or the overview. The saved files were left as they are\n");
        return same;
    }
    output("report.json",text);
    for (const auto& name : names) fs::create_hard_link(stage->directory()/name,directory/name);
    std::cout << "Saved " << report.string() << " and overview-1.jpg"
              << (pages > 1 ? " to overview-"+std::to_string(pages)+".jpg" : "") << '\n';
    return true;
}
}

int sim::lab::compare_command(int argc, char** argv, const fs::path& asset_dir) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << compare_usage;
        return 0;
    }
    if (argc != 2 || !output_argument(argv[1])) {
        std::cerr << compare_usage;
        return 2;
    }
    try {
        fs::path directory = argv[1];
        if (directory.filename().empty()) directory = directory.parent_path();
        const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(asset_dir));
        const auto runs = read_policy_runs(directory,assets);
        for (const auto& line : comparison_text(runs,directory.string())) std::cout << line << '\n';
        const bool saved = save_or_verify(runs,directory);
        return saved && comparison_holds(runs) ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "Native simulator compare: " << error.what() << '\n';
        return 2;
    }
}
