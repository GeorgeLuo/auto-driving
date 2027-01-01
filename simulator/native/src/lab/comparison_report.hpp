#pragma once
#include "lab/comparison.hpp"
#include "lab/overview.hpp"
#include <string>
#include <vector>

namespace sim::lab {
// Every planned drive took place and completed, its evidence holds, and every
// policy repeated itself.
bool comparison_holds(const PolicyRuns& runs);

// Measurements of every drive and pair. Nothing in it depends on wall time.
Json comparison_document(const PolicyRuns& runs);

// A short summary for a terminal. Conditions name the levels that lead to an
// outcome. `directory` comes before the tapes that it points to.
std::vector<std::string> comparison_text(const PolicyRuns& runs, const std::string& directory);

// The paths of all policies from every start. Cases of one map in which all
// drives are equal share a picture.
Overview comparison_overview(const PolicyRuns& runs);
}
