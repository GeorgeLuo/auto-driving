#pragma once
#include "core/json.hpp"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace sim::lab {
// The file behind a scenario that someone edits. It replaces only a file that
// still holds what it last read or wrote. The maps that come with the
// simulator are never written, wherever a copy of them lies.
class SceneFile {
public:
    // New files go into this directory. The originals are the bundled maps.
    SceneFile(std::filesystem::path directory, std::filesystem::path originals);

    Json open(const std::filesystem::path& path); // an original opens as a copy with a new name
    void begin(const std::string& name);          // not saved yet
    // A scenario with another name than before goes into another file.
    std::filesystem::path save(const Json& document);

    const std::optional<std::filesystem::path>& path() const { return path_; } // none before it is saved
    std::vector<std::filesystem::path> saved() const;                          // in the directory, by name
    std::string free_name(const std::string& base) const;
private:
    std::filesystem::path directory_, originals_;
    std::optional<std::filesystem::path> path_;
    std::string name_, bytes_; // of the scenario and the content, as in the file
    bool original(const std::filesystem::path& path, const Json& document) const;
};
}
