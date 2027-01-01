#pragma once
#include <vector>

namespace sim::lab {
// Extra characters of the same lettering.
enum class Icon : char { menu = 1, camera, pause, play, restart };

// Coverage of one character, row by row from 0 to 255. The mask starts two
// units left of and above the pen position. Sizes and the advance to the next
// character are in units, and each unit covers `scale` pixels of the mask.
struct Letter {
    int advance = 0, width = 0, height = 0;
    std::vector<unsigned char> coverage{};
};
Letter draw_letter(char c, int size, float scale = 1);
}
