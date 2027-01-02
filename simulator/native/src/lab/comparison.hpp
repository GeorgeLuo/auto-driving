#pragma once
#include "lab/plan.hpp"
#include "lab/tape.hpp"
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sim::lab {
// What a retained tape shows when it is replayed. It describes one drive and
// never whether a route was completed.
struct MeasuredDrive {
    Tape tape;
    std::vector<Vec> path{};              // at spawn and after every step
    std::vector<std::size_t> contacts{};  // where in the path contact began
    VehiclePose end{};
    double closest_gap = 0, closest_seconds = 0; // between the chassis and a solid or the room edge
    std::optional<double> first_contact{};       // in simulated seconds, like all other times here
};

// One drive in the record of tools/compare.py.
struct PolicyRun {
    Json record;                                 // as written by the runner
    std::optional<MeasuredDrive> measured{};     // only with evidence that holds
    std::string problem{};                       // why the evidence does not hold
    bool complete() const { return record.at("status") == "complete"; }
};

// Whether the same policy did exactly the same again. No value without two
// drives to compare.
struct Repeat { bool same; std::optional<double> differs_at{}; bool same_commands = true; };
std::optional<Repeat> compare_repeats(const std::vector<PolicyRun>& runs);

// Only count a policy from a given start if every planned drive completed,
// the evidence held and the repeats agreed. Retain the rest for diagnosis.
enum class Ending { missing, broken, failed, different, contact, clear };
struct Series {
    std::vector<PolicyRun> runs{};
    std::optional<Repeat> repeat{};
    Ending ending = Ending::missing;
    void assess(std::size_t planned);
    const PolicyRun* result() const {
        return ending == Ending::contact || ending == Ending::clear ? &runs.front() : nullptr;
    }
};

// All drives from one start, for each policy in the order of the repeats.
// Drives that did not take place are missing at the end.
struct PolicyCase {
    std::string id, map;
    Levels levels{};
    std::vector<std::string> warnings{};         // from the check of this start
    ImageRequest image{};                        // checked camera
    std::vector<Series> series{};                // by policy and repeat
    std::shared_ptr<const World> start{};        // null without any usable evidence
    std::string first_image{};                   // digest of what every policy saw first
};

struct PolicyRuns {
    Json record; // without the runs
    std::uint32_t checksum = 0; // the complete record, including failed drives
    std::size_t decisions = 0, steps = 0, delay = 0, repeats = 0;
    std::vector<std::string> policies{}; // the first one is the baseline
    std::vector<PolicyCase> cases{};
};

// Tell a comparison from the other recordings that can be inspected. It says
// nothing about the content of the record.
bool holds_policy_runs(const std::filesystem::path& directory);

// Read a comparison directory and replay every tape in it. A bad tape spoils
// only its own drive. A bad record is an error.
PolicyRuns read_policy_runs(const std::filesystem::path& directory, std::shared_ptr<const AssetCatalog> assets);

// The same in parts, for a display that shows each case once it is ready. The
// record comes first and opens no tape, so no drive in it counts yet. Then
// check the cases in any order. Raising `stop` ends a check between two steps
// by throwing Stopped, which leaves the case unfinished.
struct Stopped {};
PolicyRuns read_policy_record(const std::filesystem::path& directory);
void check_policy_case(const PolicyRuns& plan, PolicyCase& entry, const std::filesystem::path& directory,
                       const std::shared_ptr<const AssetCatalog>& assets, const std::atomic_bool* stop = nullptr);

// A comparison uses decoded exposures at regular intervals, with each
// command taking effect after the hold. Failed drives can end on an image.
bool follows_schedule(const Tape& tape, std::size_t steps, std::size_t delay);

bool same_command(const Input& a, const Input& b);

// The first step at which two drives got different commands.
std::optional<std::size_t> first_difference(const Tape& a, const Tape& b);

// Two comparable series from the same start over the full schedule.
struct PairedDrives {
    std::size_t steps = 0;
    std::optional<double> differs_at{}; // simulated seconds, or nothing for the same commands
    Separation gap{};
};
std::optional<PairedDrives> pair_drives(const Series& first, const Series& second);
}
