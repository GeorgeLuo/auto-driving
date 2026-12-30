#pragma once
#include "server/world.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace sim::lab {

// Shared command representation for lab recordings and feedback.
Json recorded_input(const Input& input);

// One run from spawn under a fixed configuration. All results are evaluator-only.
class Tape {
public:
    static constexpr std::size_t max_steps = 216000; // one hour at 60 Hz

    explicit Tape(Json configuration);
    const Json& configuration() const { return configuration_; }
    Json comparison_configuration(const Json& fidelity_overrides) const;
    std::size_t size() const { return runs_.empty() ? 0 : runs_.back().end; }
    Input input_at(std::size_t step) const; // command for frame step -> step + 1
    void append(const World& world); // immediately after each step(), including idle

    Json evaluator() const;
    void save(const std::filesystem::path& path) const;
    static Tape load(const std::filesystem::path& path);

private:
    struct Run {
        std::size_t end; // exclusive cumulative step count
        Input input;
    };
    Json configuration_;
    std::vector<Run> runs_;
    VehiclePose pose_;
    std::size_t contacts_ = 0;
    double length_ = 0, seconds_ = 0;
    double peak_lift_ = 0, peak_pitch_ = 0;
    std::uint32_t trace_ = 2166136261u;
};

// Pointwise horizontal displacement between two synchronized drives.
struct Separation {
    double current = 0, peak = 0;
    void measure(Vec a, Vec b);
    double rms() const;
private:
    double squared_ = 0;
    std::size_t steps_ = 0;
};

// Verify from spawn and optionally compare with a second World under the same commands.
Json replay(const Tape& tape, std::shared_ptr<const AssetCatalog> assets,
            const Json& fidelity_overrides = Json::object());

}
