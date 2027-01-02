#pragma once
#include "lab/images.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace sim::lab {
// The inspector reads saved evidence only. An empty output, reason or image
// means the recording did not supply it. Times use the recording's clock.
inline constexpr std::array<const char*,9> slice_tabs{
    "camera", "perception", "observation", "memory", "proposal",
    "plan", "action", "delivery", "slam"
};
struct SliceDetail {
    std::string output, reason;
    std::optional<double> duration_ms;
};
struct SliceFrame {
    std::size_t index{};
    double time_ms{};
    std::string image;
    std::optional<std::uint32_t> image_hash;
    std::array<SliceDetail,slice_tabs.size()> details;
    std::string proposed, requested, applied;
    std::string outcome; // Simulator evaluator or host delivery status
    std::optional<double> cycle_ms;
    bool contact{};
};
struct Slice {
    std::filesystem::path directory;
    std::string source;
    bool lab{};
    ImageSize expected{};
    std::vector<SliceFrame> frames;
};
struct Inspection {
    Slice a;
    std::optional<Slice> b;
    std::optional<std::size_t> cut;
};

// first is an absolute lab step (0 also selects the first common lab step)
// or a zero-based Automa entry position. Comparison requires matching clocks
// and indices. A fork root automatically selects both branches.
Inspection read_slice(const std::filesystem::path& path, std::size_t first,
                      std::size_t count, const std::filesystem::path& compare = {});
std::vector<unsigned char> slice_jpeg(const Slice& slice, std::size_t position);
}
