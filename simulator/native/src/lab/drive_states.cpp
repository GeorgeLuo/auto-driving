#include "lab/drive_states.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
// Copying a world costs about as much as a few dozen steps.
constexpr std::size_t least_spacing = 128, most_saved = 256;
}

DriveStates::DriveStates(const Tape& tape, World start)
    : tape_(tape), spacing_(std::max(least_spacing,tape.size()/most_saved+1)), front_(std::move(start)),
      saved_{front_}, after_(1) {
    after_.reserve(tape.size()+1);
}

bool DriveStates::advance(std::size_t steps) {
    for (;steps && known()<tape_.size();--steps) {
        front_.input = tape_.input_at(known());
        front_.step();
        const auto applied = front_.applied_input();
        after_.push_back({float(applied.steering),float(applied.throttle*(int(applied.forward)-int(applied.reverse))),
                          float(front_.fidelity_state().applied_speed),front_.last_step.contact_limited});
        if (known()%spacing_ == 0) saved_.push_back(front_);
    }
    return known() == tape_.size();
}

World DriveStates::at(std::size_t state) const {
    if (state > known()) throw std::out_of_range("State after the known part of the drive");
    World world = saved_[state/spacing_];
    while (world.frame < state) {
        world.input = tape_.input_at(std::size_t(world.frame));
        world.step();
    }
    return world;
}
}
