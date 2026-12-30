#pragma once
#include "lab/survey.hpp"
#include "lab/tape.hpp"
#include <deque>
#include <functional>
#include <memory>
#include <optional>

namespace sim::lab {
enum class Mode { drive, sprint, replay, watch };

struct Keys {
    bool forward = false, reverse = false, left = false, right = false;
    bool brake = false, precision = false;
};

struct TracePoint {
    double seconds;
    double command, speed; // signed fractions of full speed
    bool contact;
};

struct Metrics {
    Survey survey;
    std::deque<Vec> trail;
    static constexpr double history_seconds = 4;
    std::deque<TracePoint> history;
    double distance = 0;
    int contacts = 0; // rising edges of contact_limited
    bool in_contact = false;

    void observe(const World& world);
private:
    uint64_t last_scan_ = 0;
};

struct Comparison {
    World world;
    Metrics metrics;
    Separation gap;
};

// Local drives have exactly one writer. Replays read commands from a tape.
// A watch is a series of immutable observations from the loopback server.
class Drive {
public:
    static constexpr double sprint_seconds = 45;

    Drive(World initial, Mode mode, std::shared_ptr<const Tape> source = {});
    // Only for a local recording. Return false to hold a tick until
    // acquisition can accept the complete pre-command observation.
    std::function<bool(const World&)> before_step;
    // Observe completed local ticks including every catch-up and queued step.
    // The optional second world is the concurrent replay comparison.
    using TickObserver = std::function<void(const World&,const World*)>;
    TickObserver after_step;
    void advance(double elapsed_seconds, Keys keys);
    void single_step(Keys keys);
    void pause(bool paused);
    void observe(World observed);
    void compare(const Json& fidelity);

    const World& world() const { return world_; }
    const Metrics& metrics() const { return metrics_; }
    const auto& comparison() const { return comparison_; }
    Mode mode() const { return mode_; }
    bool finished() const { return finished_; }
    bool paused() const { return !world_.playing; }
    double score() const;
    const Tape* tape() const { return source_ ? source_.get() : recording_.get(); }
    // During replay tape() includes future commands. This is the prefix executed by A.
    const Tape* executed_tape() const { return recording_.get(); }
    std::shared_ptr<const Tape> last_run() const { return source_ ? source_ : recording_; }
    bool verified() const;

private:
    World world_;
    Mode mode_;
    Metrics metrics_;
    std::shared_ptr<const Tape> source_;
    std::shared_ptr<Tape> recording_;
    std::optional<Comparison> comparison_;
    double accumulated_ = 0;
    bool finished_ = false;

    bool step(Keys keys);
};
}
