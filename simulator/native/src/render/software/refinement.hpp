#pragma once
#include "core/image.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace sim::software {
// Rank edges with the same contrast metric in both photographic models.
// Keep at most a quarter of the frame, independent of tile completion order.
template<class Part>
std::pair<std::vector<unsigned char>,int> refinement(const LinearRgbImage& image, Part part) {
    const int width = image.size.width, height = image.size.height;
    std::vector<float> tone(size_t(width)*height);
    for (size_t i=0;i<tone.size();++i) {
        const double* c = image.channels.data()+3*i;
        tone[i] = float(std::sqrt(std::min(4.,.3*c[0]+.59*c[1]+.11*c[2])));
    }
    std::vector<unsigned char> edge(size_t(width)*height);
    std::array<size_t,256> ranks{};
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        const size_t i = size_t(y)*width+x;
        float step = 0;
        // On one surface only a print or a joint is worth more rays.
        auto compare = [&](size_t j) {
            const float gap = std::abs(tone[i]-tone[j]);
            step = std::max(step,part(i) == part(j) ? gap-.15f : gap);
        };
        if (x) compare(i-1);
        if (x+1 < width) compare(i+1);
        if (y) compare(i-width);
        if (y+1 < height) compare(i+width);
        edge[i] = static_cast<unsigned char>(std::clamp(step*1020,0.f,255.f));
        ++ranks[edge[i]];
    }
    int threshold = 256;
    for (size_t count=0;threshold > 12 && count+ranks[threshold-1] <= edge.size()/4;) count += ranks[--threshold];
    return {std::move(edge),threshold};
}
}
