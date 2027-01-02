#pragma once
#include "lab/comparison.hpp"
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace sim::lab {
// What a policy had received and what the car was told at one point of a drive.
// State n is the one after n steps. The command at n controls the step from n
// to n+1, so it is found at the state before that step.
struct Moment {
    std::size_t state = 0;
    std::optional<std::size_t> image{};  // latest image received, counted from 0
    std::optional<std::size_t> source{}; // image that led to the command, none for the neutral start
    std::optional<Input> command{};      // none at the end of the drive
    std::optional<Input> previous{};     // none at spawn
    // The delay still holds an action from before the latest image.
    bool waiting() const { return command && image != source; }
};
Moment moment_at(const Tape& tape, std::size_t steps, std::size_t delay, std::size_t state);

// "L 0.38  0.60 fwd". Steering names the side instead of using a sign. Ask for
// enough digits that two different commands never look the same.
std::string command_text(const Input& input, int digits = 2);
std::string steering_text(double left, int digits = 2);
int telling_digits(const Input& a, const Input& b);

// Two drives from the same start on one clock. Either can be missing. The
// simulator is deterministic, so both stay in the same state and deliver the
// same images until their commands differ.
class DrivePair {
public:
    DrivePair() = default;
    DrivePair(const MeasuredDrive* left, const MeasuredDrive* right);
    const MeasuredDrive* drive(int side) const { return drives_[side]; }
    std::size_t end() const { return end_; }        // of the longer drive
    std::size_t shared() const { return shared_; }  // the last state that both have in common
    std::optional<std::size_t> differs() const { return differs_; } // where the commands first differ
    std::size_t landing() const;                    // what to look at first
    std::optional<double> apart(std::size_t state) const;           // while both drives last
    std::optional<std::size_t> next_contact(std::size_t state) const; // starts over after the last one
    bool contact_begins(int side, std::size_t state) const;
private:
    std::array<const MeasuredDrive*,2> drives_{};
    std::size_t end_ = 0, shared_ = 0;
    std::optional<std::size_t> differs_{};
};

// The drive to show for a policy: the one that counts, or else the first that
// left usable evidence. Then the first repeat that did something else.
std::optional<std::size_t> shown_run(const Series& series);
std::optional<std::size_t> different_run(const Series& series);

// How much the choice between two policies matters from one start.
enum class Contrast { contact, commands, same, excluded };
struct PairResult {
    Contrast kind = Contrast::excluded;
    std::optional<double> differs_at{}; // simulated seconds
    double apart = 0;                   // largest distance at any step
};
PairResult contrast(const PolicyCase& entry, std::size_t first, std::size_t second);
// Cases in the order of their kind, each with the widest separation first.
std::vector<std::size_t> most_different(const std::vector<PairResult>& results);
}
