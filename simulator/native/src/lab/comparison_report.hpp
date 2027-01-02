#pragma once
#include "lab/comparison.hpp"
#include "lab/overview.hpp"
#include <string>
#include <vector>

namespace sim::lab {
// The colour of each policy on every sheet and in the desktop view.
inline constexpr Tone policy_tones[] = {{92,170,255},{245,150,66},{62,207,142},{200,150,255}};

// Every planned drive took place and completed, its evidence holds, and every
// policy repeated itself.
bool comparison_holds(const PolicyRuns& runs);

// How much of the comparison took place, and whether its drives repeat.
std::string comparison_headline(const PolicyRuns& runs);

// The result of a policy from one start, or the reason why it does not count.
std::string series_outcome(const Series& series);

// Contact with one of two policies but not with the other, with the levels
// that lead to it, over all cases of a map.
std::vector<std::string> contact_changes(const PolicyRuns& runs, const std::string& map, std::size_t first, std::size_t second);

// Measurements of every drive and pair. Nothing in it depends on wall time.
Json comparison_document(const PolicyRuns& runs);

// A short summary for a terminal. Conditions name the levels that lead to an
// outcome. `directory` comes before the tapes that it points to.
std::vector<std::string> comparison_text(const PolicyRuns& runs, const std::string& directory);

// The paths of all policies from every start. Cases of one map in which all
// drives are equal share a picture.
Overview comparison_overview(const PolicyRuns& runs);
}
