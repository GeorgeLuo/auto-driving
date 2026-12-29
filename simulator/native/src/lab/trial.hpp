#pragma once
#include "lab/tape.hpp"
#include "server/protocol.hpp"
#include <functional>
#include <optional>
#include <string>

namespace sim::lab {

struct EpisodeOptions {
    std::size_t first = 0, steps = 0, stride = 1; // zero steps selects the remainder
    ImageRequest image{320, 240, .8};
    // Optional live recording source, called once per sampled absolute
    // pre-step index. Supply the actual front JPEG. Empty bytes are an error.
    std::function<std::vector<unsigned char>(std::size_t)> recorded_jpeg{};
    Json capture = nullptr; // optional manifest metadata, never controller input
    // Only called on sampled steps. Camera source/delivery times and player view.
    std::function<Json(std::size_t)> sample_metadata{};
};

// Pre-step evidence only. JPEG and decoded RGB are borrowed for this call.
struct TrialObservation {
    std::size_t step;
    double time_seconds, dt_seconds;
    std::optional<Input> previous_command, previous_applied;
    Input proposal;
    int width, height;
    const std::vector<unsigned char>& jpeg;
    const std::vector<unsigned char>& rgb;
    Json sample = nullptr;
};

struct TrialDecision {
    Input command;
    std::string reason;
};

struct TrialController {
    std::string name;
    std::function<TrialDecision(const TrialObservation&)> decide;
};

TrialController edge_controller();
TrialController color_controller();

// Each operation writes a new directory and returns its manifest.
Json export_episode(const Tape& tape, const std::filesystem::path& output,
                    std::shared_ptr<const AssetCatalog> assets, const Renderer& renderer,
                    const EpisodeOptions& options = {});

// Cut is the absolute, zero-based step of a saved image. Each branch takes
// 'steps' decisions, including the decision at cut, then stops.
Json fork_episode(const std::filesystem::path& episode, const std::filesystem::path& output,
                  std::size_t cut, std::size_t steps, std::shared_ptr<const AssetCatalog> assets,
                  const Renderer& renderer, TrialController a = edge_controller(),
                  TrialController b = color_controller());

}
