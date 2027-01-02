#include "lab/scene_file.hpp"
#include "lab/files.hpp"
#include "lab/scene.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace fs = std::filesystem;
namespace {
std::string name_of(const Json& document) { return document.at("scenarioId").get<std::string>(); }

// The name becomes a file name and the name of a case in native-sim-check.
void check_name(const std::string& name) {
    auto plain = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; };
    if (name.empty() || name.size() > 100 || !plain(name[0]) ||
        !std::all_of(name.begin(),name.end(),[&](char c) { return plain(c) || c == '.' || c == '-' || c == '+'; }))
        throw std::invalid_argument("The name has to work as a file name. Use letters, digits and _ . - +");
}

std::vector<fs::path> json_files(const fs::path& directory) {
    std::vector<fs::path> files;
    std::error_code missing;
    for (const auto& entry : fs::directory_iterator(directory,missing))
        if (entry.is_regular_file() && entry.path().extension() == ".json") files.push_back(entry.path());
    std::sort(files.begin(),files.end());
    return files;
}
}

SceneFile::SceneFile(fs::path directory, fs::path originals) : directory_(std::move(directory)), originals_(std::move(originals)) {}

bool SceneFile::original(const fs::path& path, const Json& document) const {
    std::error_code ignored;
    for (const auto& file : json_files(originals_))
        if (fs::equivalent(file,path,ignored) || read_scene(file) == document) return true;
    return false;
}

Json SceneFile::open(const fs::path& path) {
    const auto target = fs::canonical(path);
    std::string bytes;
    auto document = read_scene(target,&bytes);
    if (!document.is_object() || !document.contains("scenarioId") || !document.at("scenarioId").is_string())
        throw std::invalid_argument(path.filename().string()+" is not a scenario");
    if (original(target,document)) {
        const auto name = free_name(path.stem().string()+"-copy");
        document["scenarioId"] = name;
        begin(name);
        return document;
    }
    path_ = target;
    bytes_ = std::move(bytes);
    name_ = name_of(document);
    return document;
}

void SceneFile::begin(const std::string& name) {
    path_.reset();
    name_ = name;
    bytes_.clear();
}

fs::path SceneFile::save(const Json& document) {
    const auto name = name_of(document);
    auto bytes = scene_text(document);
    if (bytes.size() > 1<<20) throw std::length_error("The map is larger than 1 MiB");
    const bool same = path_ && name == name_;
    if (!same) check_name(name);
    const auto directory = path_ ? path_->parent_path() : directory_;
    const auto path = same ? *path_ : directory/(name+".json");
    if (same) {
        std::string found;
        try { found = read_recording_file<std::string>(path,1<<20); } catch (const std::exception&) {}
        if (found != bytes_)
            throw std::runtime_error(path.filename().string()+" has changed on disk. Give this map another name to keep both");
    } else {
        if (!directory.empty()) fs::create_directories(directory);
        if (fs::exists(fs::symlink_status(path)))
            throw std::runtime_error("There already is a "+path.filename().string()+". Give this map another name");
    }
    write_complete_file(path,bytes,same);
    path_ = path;
    name_ = name;
    bytes_ = std::move(bytes);
    return path;
}

std::vector<fs::path> SceneFile::saved() const { return json_files(directory_); }

std::string SceneFile::free_name(const std::string& base) const {
    std::set<std::string> taken;
    for (const auto& file : saved()) taken.insert(file.stem().string());
    auto name = base;
    for (int i=2;taken.count(name);++i) name = base+"-"+std::to_string(i);
    return name;
}
}
