#pragma once
#include "lab/tape.hpp"
#include "sensor/profile.hpp"
#include <cstddef>
#include <iosfwd>
#include <memory>
#include <string_view>
#include <vector>

namespace sim::lab {
struct LockstepOptions {
    ImageRequest image{320,240,.8};
    bool decoded = true; // deliver the JPEG's RGB pixels instead of its bytes
    std::size_t max_steps = Tape::max_steps;
};

// Apply one experimental change to a scenario. This is a JSON merge patch with
// two differences. Null is an error instead of a request to delete a field. And
// an object where the scenario has a list changes the entries with these IDs,
// as in {"map": {"obstacles": {"crate": {"x": 1}, "shelf": {"remove": true}}}}.
Json varied_scene(Json scene, const Json& patch);

// A paused car at spawn. Nothing drives the tour here, so the start of a tour
// cannot veto the spawn.
World spawned(Json scene, std::shared_ptr<const AssetCatalog> assets);

// One drive from spawn that advances only on request. Replies contain the
// front camera and simulated time. Everything else about the world stays in
// the tape, which belongs to the evaluator.
class Lockstep {
public:
    static constexpr std::size_t max_action_steps = 600, max_request = 4096;
    using Image = std::vector<unsigned char>;
    struct Reply {
        Json header;
        std::shared_ptr<const Image> image{}; // sent right after the header
    };

    Lockstep(Json scene, std::shared_ptr<const AssetCatalog> assets, std::shared_ptr<const Renderer> renderer,
             LockstepOptions options = {});
    Json ready() const;
    // A refused request leaves the vehicle, its controls and time unchanged.
    Reply respond(std::string_view request);
    bool closed() const { return closed_; }
    const Tape& tape() const { return tape_; }

private:
    World world_;
    Tape tape_;
    std::shared_ptr<const Renderer> renderer_;
    LockstepOptions options_;
    // Repeated observations at one stamp share one immutable exposure.
    std::shared_ptr<const Image> exposure_;
    bool closed_ = false;

    Json stamped(const char* type) const;
    std::size_t accept_action(const Json& request);
};

// Answer one JSON line at a time until the session closes or the input ends
// between requests. Throws if either stream breaks off anywhere else.
void serve(Lockstep& session, std::istream& input, std::ostream& output);
}
