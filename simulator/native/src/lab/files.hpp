#pragma once
#include "core/json.hpp"
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace sim::lab {
std::string episode_image(std::size_t step);

// Accidental-corruption check only. The file name always comes from the step.
inline constexpr std::uint32_t recording_offset = 2166136261u;
template<class Sequence>
std::uint32_t recording_checksum(const Sequence& bytes, std::uint32_t value = recording_offset) {
    for (unsigned char byte : bytes) value = (value ^ byte) * 16777619u;
    return value;
}

// Recordings may arrive from another machine. Only open complete, regular
// files. Each format supplies its own byte, nesting and object limits.
std::size_t recording_size(const std::filesystem::path& path, std::size_t limit);
Json recording_json(std::string_view text, int max_depth, std::size_t max_events);

template<class Buffer>
Buffer read_recording_file(const std::filesystem::path& path, std::size_t limit) {
    Buffer bytes(recording_size(path,limit),0);
    std::ifstream file(path,std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(bytes.data()),bytes.size()) ||
        file.peek() != std::char_traits<char>::eof() || file.bad())
        throw std::invalid_argument("Incomplete recording file");
    return bytes;
}

template<class Buffer>
void write_recording_file(const std::filesystem::path& path, const Buffer& bytes) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path,std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
    out.close();
}

// Write a file beside its destination first, so that a failure never leaves half
// of it or harms an earlier one. Without permission to replace, an existing file
// is an error, even if another program creates it at the last moment.
void write_complete_file(const std::filesystem::path& path, std::string_view bytes, bool replace);

// Stage beside a fresh destination, and expose the directory only after
// all images, streams and manifests have been written successfully.
class RecordingOutput {
public:
    explicit RecordingOutput(std::filesystem::path path);
    RecordingOutput(const RecordingOutput&) = delete;
    RecordingOutput& operator=(const RecordingOutput&) = delete;
    ~RecordingOutput();
    const std::filesystem::path& directory() const { return stage_; }
    void finish();
private:
    std::filesystem::path path_, stage_;
};
}
