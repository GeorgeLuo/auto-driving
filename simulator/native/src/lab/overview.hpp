#pragma once
#include "lab/images.hpp"
#include <functional>
#include <string>
#include <vector>

namespace sim::lab {
struct OverviewNote { bool failed; std::string text; };

// One recorded front camera image. Without one, the notes take its place.
struct OverviewTile {
    std::string title, caption;
    std::vector<OverviewNote> notes{};
    std::vector<unsigned char> jpeg{};
    std::string mark{}; // a word or two about the picture itself
};

struct OverviewSection {
    std::string title, summary; // no heading without a title
    std::vector<OverviewNote> notes{};
    std::vector<OverviewTile> tiles{};
    int columns = most_columns; // where rows wrap
    static constexpr int most_columns = 6;
};

// Draw contact sheets for people. Long ones continue on another page.
using OverviewPage = std::function<void(const DecodedImage&)>;
void draw_overview(const std::vector<OverviewSection>& sections, const OverviewPage& page);
}
