#include "lab/files.hpp"
#include "server/world.hpp"
#include <cstdio>
#include <utility>
#include <vector>

namespace sim::lab {
namespace fs = std::filesystem;

std::string episode_image(std::size_t step) {
    char name[32];
    std::snprintf(name, sizeof name, "images/%06zu.jpg", step);
    return name;
}

std::size_t recording_size(const fs::path& path, std::size_t limit) {
    if (!fs::is_regular_file(fs::symlink_status(path)))
        throw std::invalid_argument("Missing or linked recording file");
    auto size = fs::file_size(path);
    if (!size || size > limit) throw std::invalid_argument("Empty or oversized recording file");
    return std::size_t(size);
}

Json recording_json(std::string_view text, int max_depth, std::size_t max_events) {
    if (text.find('\0') != text.npos) throw std::invalid_argument("NUL in recording JSON");
    std::size_t events = 0;
    std::vector<std::size_t> fields;
    auto limit = [&](int depth, Json::parse_event_t event, Json& value) {
        using Event = Json::parse_event_t;
        if (depth > max_depth || ++events > max_events)
            throw std::invalid_argument("Recording JSON exceeds complexity limit");
        // A duplicate key collapses two input fields into one object entry.
        if (event == Event::object_start) fields.push_back(0);
        if (event == Event::key) ++fields.back();
        if (event == Event::object_end) {
            if (fields.back() != value.size()) throw std::invalid_argument("Duplicate recording key");
            fields.pop_back();
        }
        return true;
    };
    auto value = Json::parse(text,limit,false);
    if (!value.is_object()) throw std::invalid_argument("Expected a JSON recording object");
    return value;
}

void write_complete_file(const fs::path& path, std::string_view bytes, bool replace) {
    const auto status = fs::symlink_status(path);
    if (fs::exists(status) && !fs::is_regular_file(status)) throw std::invalid_argument("Expected a regular file as destination");
    const auto stage = path.parent_path()/(".saving-"+new_epoch());
    const auto file = stage/"file";
    if (!fs::create_directory(stage)) throw std::runtime_error("Cannot write beside "+path.filename().string());
    std::error_code ignored;
    try {
        write_recording_file(file,bytes);
        // Link the complete file in one operation. A second process finishing
        // at the same path cannot replace the first result.
        if (replace) fs::rename(file,path);
        else fs::create_hard_link(file,path);
    } catch (...) {
        fs::remove_all(stage,ignored);
        throw;
    }
    fs::remove_all(stage,ignored);
}

RecordingOutput::RecordingOutput(fs::path path) : path_(std::move(path)) {
    if (path_.filename().empty()) path_ = path_.parent_path();
    if (path_.filename().empty() || fs::exists(fs::symlink_status(path_)))
        throw std::invalid_argument("Expected a new output directory");
    stage_ = path_.parent_path()/(".recording-"+new_epoch());
    if (!fs::create_directory(stage_)) throw std::runtime_error("Cannot stage recording");
}

RecordingOutput::~RecordingOutput() {
    std::error_code ignored;
    if (!stage_.empty()) fs::remove_all(stage_,ignored);
}

void RecordingOutput::finish() {
    if (fs::exists(fs::symlink_status(path_))) throw std::invalid_argument("Output already exists");
    fs::rename(stage_,path_);
    stage_.clear();
}
}
