#pragma once
#include "lab/tape.hpp"
#include "server/world.hpp"
#include <cstddef>
#include <vector>

namespace sim::lab {
// The simulator at any step of a recorded drive. A first pass saves a state
// now and then, so that every later one is only a short replay away. Call
// advance() until it is done. It can be spread over many display updates.
class DriveStates {
public:
    DriveStates(const Tape& tape, World start);
    bool advance(std::size_t steps); // true once the whole drive is known
    std::size_t known() const { return after_.size()-1; }
    World at(std::size_t state) const; // up to known()

    // What the car did in the step that led to a state. All zero at spawn.
    struct Response { float steering = 0, duty = 0, speed = 0; bool contact = false; };
    const std::vector<Response>& responses() const { return after_; }
private:
    const Tape& tape_;
    std::size_t spacing_;
    World front_;
    std::vector<World> saved_;
    std::vector<Response> after_;
};
}
