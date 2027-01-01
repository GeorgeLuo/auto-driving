#pragma once
#include "lab/images.hpp"
#include <functional>
#include <string>
#include <vector>

namespace sim::lab {
struct Tone { int r, g, b; };
namespace tones {
inline constexpr Tone light{237,237,237}, grey{166,166,166}, gold{230,179,37}, coral{239,107,107};
}

// A paragraph whose first word carries a colour.
struct OverviewNote { Tone tone; std::string label, text; };

// One picture with what belongs to it. Without one, the notes take its place.
struct OverviewTile {
    std::string title, caption;
    std::vector<OverviewNote> notes{};
    std::function<DecodedImage()> picture{}; // made only when it is drawn
    std::string mark{};                      // a word or two about the picture itself
};

struct OverviewSection {
    std::string title, summary; // no heading without a title
    std::vector<OverviewNote> notes{};
    std::vector<OverviewTile> tiles{};
    int columns = most_columns; // where rows wrap
    static constexpr int most_columns = 6;
};

struct Overview {
    std::string title, subtitle;
    std::vector<OverviewNote> legend{};
    std::vector<OverviewSection> sections{};
};

// Draw contact sheets for people. Long ones continue on another page.
inline constexpr ImageSize overview_picture{240,180}; // the largest picture that is not scaled down
using OverviewPage = std::function<void(const DecodedImage&)>;
void draw_overview(const Overview& overview, const OverviewPage& page);
}
