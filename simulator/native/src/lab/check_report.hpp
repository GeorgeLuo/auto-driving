#pragma once
#include "lab/overview.hpp"
#include "lab/plan.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace sim::lab {
struct CheckResult {
    PlanCase entry;
    Json report;
    std::vector<unsigned char> image{}; // first front camera image, if there is one
};

struct CheckNote { bool failed; std::string text; };

// Results that belong together, usually all cases of one map.
struct CheckGroup {
    std::string name;
    std::vector<const CheckResult*> results{};

    std::size_t count(const char* status) const;
    std::string summary() const; // such as "6 ok, 2 with warnings"
    // Each different problem once, with the levels that lead to it.
    std::vector<CheckNote> notes() const;
    // Cases with exactly the same first image, as indices in the results.
    std::vector<std::vector<std::size_t>> pictures() const;
    std::vector<std::string> conditions(const std::vector<std::vector<std::size_t>>& cases) const;
};

// One group for each map. The groups refer to the results.
std::vector<CheckGroup> group_by_map(const Plan& plan, const std::vector<CheckResult>& results);

// The machine-readable report. `design` says how the cases were chosen.
Json check_document(const Plan& plan, const std::string& design, const std::vector<CheckResult>& results);

// Each different picture of a map with its conditions. Without cases to
// compare, all maps share one section with a tile each.
Overview check_overview(const Plan& plan, const std::vector<CheckGroup>& maps);
}
