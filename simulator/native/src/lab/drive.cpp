#include "lab/drive.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
Input manual(Keys keys, double steering, double dt) {
    if (keys.brake) return {};
    // Reach lock in 200 ms and return to centre in 125 ms of simulation time.
    double target = int(keys.left) - int(keys.right);
    double delta = (target == 0 ? 8 : 5) * dt;
    steering += std::clamp(target - steering, -delta, delta);
    return {keys.forward && !keys.reverse, keys.reverse && !keys.forward,
            steering, keys.precision ? .32 : 1.};
}
}

void Metrics::observe(const World& world) {
    auto position = world.pose.position;
    if (trail.empty() || std::hypot(trail.back().x-position.x, trail.back().z-position.z) >= .05) {
        trail.push_back(position);
        if (trail.size() > 600) trail.pop_front();
    }
    if (survey.fan().empty() ||
        world.frame - last_scan_ >= uint64_t(std::max(1., std::round(world.configuration.fps / 10)))) {
        const auto& map = *world.configuration.map;
        survey.observe(map,world.pose,body_band(world.pose,world.configuration.vehicle,map),world.tracks_objects());
        last_scan_ = world.frame;
    }
    // Never interpolate missing server observations or infer actuation from
    // the requested input. Compare it with the motion that actually occurred.
    const auto& input = world.input;
    const auto& f = world.configuration.fidelity;
    double max_step = f.drive_model == "rc" ? f.rc.full_speed/world.configuration.fps
                                             : world.configuration.vehicle.speed;
    double command = input.throttle * (int(input.forward) - int(input.reverse));
    double speed = max_step ? world.last_step.signed_distance/max_step : 0;
    history.push_back({world.simulation_time,command,speed,world.last_step.contact_limited});
    while (history.front().seconds < world.simulation_time - history_seconds) history.pop_front();

    distance += std::abs(world.last_step.signed_distance);
    if (world.last_step.contact_limited && !in_contact) ++contacts;
    in_contact = world.last_step.contact_limited;
}

Drive::Drive(World initial, Mode mode, std::shared_ptr<const Tape> source)
    : world_(std::move(initial)), mode_(mode), source_(std::move(source)) {
    if (mode_ == Mode::replay) {
        if (!source_ || source_->configuration() != world_.configuration.document)
            throw std::invalid_argument("Expected a matching replay");
        // A feedback capture at spawn is a completed zero-step replay.
        if (!source_->size()) {
            finished_ = true;
            world_.playing = false;
        }
    } else if (source_) throw std::invalid_argument("Only replay accepts a tape");
    if (mode_ != Mode::watch)
        recording_ = std::make_shared<Tape>(world_.configuration.document);
    metrics_.observe(world_);
}

void Drive::compare(const Json& fidelity) {
    if (mode_ != Mode::replay || world_.frame != 0)
        throw std::logic_error("Compare from replay spawn only");
    auto config = source_->comparison_configuration(fidelity);
    comparison_.emplace(Comparison{World(config,world_.assets),{},{}});
    comparison_->world.playing = world_.playing;
    comparison_->metrics.observe(comparison_->world);
}

bool Drive::step(Keys keys) {
    if (mode_ == Mode::watch || finished_) return false;
    if (mode_ != Mode::replay && before_step && !before_step(world_)) return false;
    if (mode_ == Mode::replay) world_.input = source_->input_at(world_.frame);
    else world_.input = manual(keys, world_.input.steering, world_.next_step_interval());
    world_.step();
    recording_->append(world_);
    metrics_.observe(world_);
    if (comparison_) {
        auto& other = *comparison_;
        other.world.input = world_.input;
        other.world.step();
        other.metrics.observe(other.world);
        other.gap.measure(world_.pose.position,other.world.pose.position);
    }
    finished_ = (source_ && world_.frame == source_->size()) ||
                (mode_ == Mode::sprint && world_.frame >= sprint_seconds * world_.configuration.fps) ||
                world_.frame >= Tape::max_steps;
    if (finished_) world_.playing = false;
    if (comparison_) comparison_->world.playing = world_.playing;
    if (after_step) after_step(world_,comparison_ ? &comparison_->world : nullptr);
    return true;
}

void Drive::advance(double elapsed, Keys keys) {
    if (paused() || mode_ == Mode::watch) return;
    const double dt = world_.next_step_interval();
    accumulated_ = std::min(8 * dt, accumulated_ + elapsed);
    while (accumulated_ >= dt && !paused()) {
        if (!step(keys)) {
            accumulated_ = dt;
            break;
        }
        accumulated_ -= dt;
    }
}

void Drive::single_step(Keys keys) {
    if (paused()) step(keys);
}

void Drive::pause(bool paused) {
    if (mode_ == Mode::watch || finished_) return;
    accumulated_ = 0;
    world_.playing = !paused;
    if (comparison_) comparison_->world.playing = !paused;
    if (paused && mode_ != Mode::replay) world_.input = {};
}

void Drive::observe(World observed) {
    if (mode_ != Mode::watch) throw std::logic_error("Only watch accepts observations");
    bool reset = observed.epoch != world_.epoch;
    if (reset) metrics_ = {};
    if (reset || observed.frame != world_.frame) metrics_.observe(observed);
    world_ = std::move(observed);
}

double Drive::score() const {
    return std::max(0., metrics_.survey.free_area() - 2 * metrics_.contacts);
}

bool Drive::verified() const {
    return finished_ && source_ && recording_->evaluator() == source_->evaluator();
}
}
