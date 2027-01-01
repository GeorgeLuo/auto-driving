#pragma once
#include "lab/lockstep.hpp"
#include <memory>
#include <string>
#include <vector>

namespace sim::lab {
// What the simulator did with one scenario at its starts. All of it belongs
// to the evaluator. It covers no route, no other pose and no controller.
struct CheckedCase {
    Json report;                         // status, problems and measurements
    Json scene{};                        // the scenario with its patch, if the patch applies
    std::vector<unsigned char> image{};  // first front camera image, if there is one
};

// An error means that the scenario cannot be used as it is. A warning means
// that it runs, but that its start probably needs attention.
CheckedCase check_case(const Json& map, const Json& patch, const ImageRequest& image,
                       std::shared_ptr<const AssetCatalog> assets, std::shared_ptr<const Renderer> renderer);

// The same report for a map that could not even be read.
CheckedCase unreadable_case(const std::string& reason);
}
