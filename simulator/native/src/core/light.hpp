#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace sim {
// Maps author colours and light levels as display codes, with 255 as white.
// A photographic image needs the light behind them, with 1 as white. Luminous
// surfaces are sources, so they stand well above anything they illuminate.
inline constexpr double source_gain = 6;

inline double scene_light(double code, bool luminous) {
    constexpr int steps = 1024;
    constexpr double top = 4; // times white
    static const auto table = [] {
        std::array<double,steps+2> values{};
        for (int i=0;i<steps+2;++i) values[i] = std::pow(i*top/steps,2.2);
        return values;
    }();
    const double x = std::max(0.,code/255);
    double light;
    if (x < top) {
        const double at = x*(steps/top);
        const int i = int(at);
        light = table[i]+(at-i)*(table[i+1]-table[i]);
    } else light = std::pow(x,2.2);
    return luminous ? source_gain*light : light;
}
}
