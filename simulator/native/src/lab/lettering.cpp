#include "lab/lettering.hpp"
#include <algorithm>
#include <cmath>
#include <sstream>

namespace sim::lab {
namespace {
struct Point { float x, y; };

// Original single-stroke lettering on a ten-unit cap height. A space
// separates coordinates, M lifts the pen and Q adds a quadratic curve.
struct Glyph { int width; const char* path; };
Glyph glyph(char c) {
    switch (c) {
    case char(Icon::menu): return {11,"0 1.5 11 1.5 M0 5 11 5 M0 8.5 11 8.5"};
    case char(Icon::camera): return {13,"0 1.5 8.5 1.5 8.5 8.5 0 8.5 0 1.5 M8.5 4.4 13 2 13 8 8.5 5.6"};
    case char(Icon::pause): return {7,"1 0 1 10 M1.7 0 1.7 10 M5.3 0 5.3 10 M6 0 6 10"};
    case char(Icon::play): return {8,"0 0 8 5 0 10 0 0 M1 1.8 6.1 5 1 8.2 1 1.8 M2 3.6 4.2 5 2 6.4 2 3.6 M2.6 5 3 5"};
    case char(Icon::restart): return {10,"9.4 5.6 Q9 9.9 4.9 9.9 Q.3 9.8 .3 5.2 Q.3 .8 4.9 .7 Q7.6 .7 9 3 M9.6 -.6 9.2 3.4 5.4 3.2"};
    case ' ': return {3,""};
    case 'A': return {8,"0 10 4 0 8 10 M2 6 6 6"};
    case 'B': return {7,"0 0 4 0 Q7 0 7 2.5 Q7 5 4 5 0 5 M4 5 Q7 5 7 7.5 Q7 10 4 10 0 10 0 0"};
    case 'C': return {7,"7 2 Q6 0 4 0 Q0 0 0 4 0 6 Q0 10 4 10 Q6 10 7 8"};
    case 'D': return {7,"0 10 0 0 3 0 Q7 0 7 4 7 6 Q7 10 3 10 0 10"};
    case 'E': return {6,"6 0 0 0 0 10 6 10 M0 5 5 5"};
    case 'F': return {6,"6 0 0 0 0 10 M0 5 5 5"};
    case 'G': return {7,"7 2 Q6 0 4 0 Q0 0 0 4 0 6 Q0 10 4 10 Q6 10 7 9 7 5.5 4 5.5"};
    case 'H': return {7,"0 0 0 10 M0 5 7 5 M7 0 7 10"};
    case 'I': return {0,"0 0 0 10"};
    case 'J': return {6,"6 0 6 7 Q6 10 3 10 Q0 10 0 7"};
    case 'K': return {7,"0 0 0 10 M0 6.5 6.5 0 M3 4 7 10"};
    case 'L': return {6,"0 0 0 10 6 10"};
    case 'M': return {9,"0 10 0 0 4.5 7 9 0 9 10"};
    case 'N': return {7,"0 10 0 0 7 10 7 0"};
    case 'O': return {8,"4 0 Q8 0 8 4 8 6 Q8 10 4 10 Q0 10 0 6 0 4 Q0 0 4 0"};
    case 'P': return {7,"0 10 0 0 4 0 Q7 0 7 3 Q7 6 4 6 0 6"};
    case 'Q': return {8,"4 0 Q8 0 8 4 8 6 Q8 10 4 10 Q0 10 0 6 0 4 Q0 0 4 0 M5 7 8.5 10.5"};
    case 'R': return {7,"0 10 0 0 4 0 Q7 0 7 3 Q7 5.7 4 5.7 0 5.7 M4 5.7 7 10"};
    case 'S': return {7,"6.7 1.4 Q5.5 0 3.5 0 Q0 0 0 2.5 Q0 4.4 3.5 5 Q7 5.6 7 7.5 Q7 10 3.5 10 Q1 10 0 8.5"};
    case 'T': return {8,"0 0 8 0 M4 0 4 10"};
    case 'U': return {7,"0 0 0 6.5 Q0 10 3.5 10 Q7 10 7 6.5 7 0"};
    case 'V': return {8,"0 0 4 10 8 0"};
    case 'W': return {12,"0 0 2.8 10 6 1 9.2 10 12 0"};
    case 'X': return {7,"0 0 7 10 M0 10 7 0"};
    case 'Y': return {8,"0 0 4 6 8 0 M4 6 4 10"};
    case 'Z': return {7,"0 0 7 0 0 10 7 10"};
    case 'a': return {6,"6 3 6 10 M6 6 Q6 3 3 3 Q0 3 0 6.5 Q0 10 3 10 Q6 10 6 7"};
    case 'b': return {6,"0 0 0 10 M0 6 Q0 3 3 3 Q6 3 6 6.5 Q6 10 3 10 Q0 10 0 7"};
    case 'c': return {5,"5 4 Q4 3 3 3 Q0 3 0 6.5 Q0 10 3 10 Q4 10 5 9"};
    case 'd': return {6,"6 0 6 10 M6 6 Q6 3 3 3 Q0 3 0 6.5 Q0 10 3 10 Q6 10 6 7"};
    case 'e': return {6,"0 6.5 6 6.5 Q6 3 3 3 Q0 3 0 6.5 Q0 10 3.3 10 Q5 10 5.6 9"};
    case 'f': return {4,"1 10 1 2 Q1 -.5 4 0 M0 3.5 3.5 3.5"};
    case 'g': return {6,"6 3 6 9 Q6 13.5 .8 11.5 M6 6 Q6 3 3 3 Q0 3 0 6 Q0 9 3 9 Q6 9 6 6"};
    case 'h': return {6,"0 0 0 10 M0 6 Q0 3 3 3 Q6 3 6 6 6 10"};
    case 'i': return {0,"0 .2 0 .5 M0 3.4 0 10"};
    case 'j': return {2,"2 .2 2 .5 M2 3.4 2 10 Q2 12 0 12"};
    case 'k': return {5,"0 0 0 10 M0 7.4 5 3 M2.3 5.5 5.4 10"};
    case 'l': return {2,"0 0 0 8 Q0 10 2 10"};
    case 'm': return {9,"0 3 0 10 M0 5.5 Q0 3 2.3 3 Q4.5 3 4.5 5.5 4.5 10 M4.5 5.5 Q4.5 3 6.8 3 Q9 3 9 5.5 9 10"};
    case 'n': return {6,"0 3 0 10 M0 6 Q0 3 3 3 Q6 3 6 6 6 10"};
    case 'o': return {6,"3 3 Q6 3 6 6.5 Q6 10 3 10 Q0 10 0 6.5 Q0 3 3 3"};
    case 'p': return {6,"0 3 0 12 M0 6 Q0 3 3 3 Q6 3 6 6 Q6 9 3 9 Q0 9 0 6"};
    case 'q': return {6,"6 3 6 12 M6 6 Q6 3 3 3 Q0 3 0 6 Q0 9 3 9 Q6 9 6 6"};
    case 'r': return {4,"0 3 0 10 M0 6.5 Q0 3 4 3"};
    case 's': return {5,"5 4 Q4.3 3 2.5 3 Q0 3 0 4.8 Q0 6 2.5 6.5 Q5 7 5 8.2 Q5 10 2.5 10 Q1 10 0 9"};
    case 't': return {4,"1 1 1 8 Q1 10 4 10 M0 3.5 4 3.5"};
    case 'u': return {6,"0 3 0 7 Q0 10 3 10 Q6 10 6 7 M6 3 6 10"};
    case 'v': return {6,"0 3 3 10 6 3"};
    case 'w': return {9,"0 3 2.3 10 4.5 3 6.7 10 9 3"};
    case 'x': return {5,"0 3 5 10 M5 3 0 10"};
    case 'y': return {6,"0 3 3 10 M6 3 3 10 Q2.3 12 .5 12"};
    case 'z': return {5,"0 3 5 3 0 10 5 10"};
    case '0': return {7,"3.5 0 Q7 0 7 4 7 6 Q7 10 3.5 10 Q0 10 0 6 0 4 Q0 0 3.5 0"};
    case '1': return {7,".8 2.4 4 0 4 10 M1 10 7 10"};
    case '2': return {7,"0 2.5 Q.5 0 3.5 0 Q7 0 7 2.6 Q7 4 5 5.6 0 10 7 10"};
    case '3': return {7,"0 1.3 Q1 0 3.5 0 Q6.7 0 6.7 2.5 Q6.7 5 3 5 Q7 5 7 7.5 Q7 10 3.5 10 Q1 10 0 8.5"};
    case '4': return {7,"5.5 10 5.5 0 0 7 7 7"};
    case '5': return {7,"6.5 0 .5 0 0 5 Q1.5 4 3.6 4 Q7 4 7 7 Q7 10 3.5 10 Q1 10 0 8.5"};
    case '6': return {7,"6 1 Q5 0 3.5 0 Q0 0 0 5 0 7 Q0 10 3.5 10 Q7 10 7 7 Q7 4 3.5 4 Q1 4 0 6"};
    case '7': return {7,"0 0 7 0 2 10"};
    case '8': return {7,"3.5 5 Q.4 5 .4 2.5 Q.4 0 3.5 0 Q6.6 0 6.6 2.5 Q6.6 5 3.5 5 Q0 5 0 7.5 Q0 10 3.5 10 Q7 10 7 7.5 Q7 5 3.5 5"};
    case '9': return {7,"1 9 Q2 10 3.5 10 Q7 10 7 5 7 3 Q7 0 3.5 0 Q0 0 0 3 Q0 6 3.5 6 Q6 6 7 4"};
    case '-': return {5,"0 5.5 5 5.5"};
    case '+': return {6,"0 5 6 5 M3 2 3 8"};
    case '/': return {5,"0 11 5 -1"};
    case ':': return {1,"0 3 0 3.4 M0 8 0 8.4"};
    case '.': return {1,"0 9.6 0 10"};
    case '%': return {9,"1 10 8 0 M0 1.5 Q0 0 1.5 0 Q3 0 3 1.5 Q3 3 1.5 3 Q0 3 0 1.5 M6 8.5 Q6 7 7.5 7 Q9 7 9 8.5 Q9 10 7.5 10 Q6 10 6 8.5"};
    case '<': return {4,"4 1 0 5 4 9"};
    case '>': return {4,"0 1 4 5 0 9"};
    case '_': return {6,"0 10 6 10"};
    case '!': return {1,"0 0 0 6.6 M0 9.6 0 10"};
    case '"': return {3,"0 0 0 2.4 M3 0 3 2.4"};
    case '#': return {8,"3 0 1 10 M7 0 5 10 M0 3.3 8 3.3 M0 6.7 8 6.7"};
    case '$': return {6,"6 2 Q5 1 3 1 Q0 1 0 3 Q0 4.5 3 5 Q6 5.5 6 7 Q6 9 3 9 Q1 9 0 8 M3 -.5 3 10.5"};
    case '&': return {8,"8 10 2 4 Q0 2 1 1 Q2 0 3 0 Q5 0 5 2 Q5 3 2 5 Q0 6 0 8 Q0 10 3 10 Q6 10 8 5"};
    case '\'': return {1,"1 0 0 2.4"};
    case '(': return {3,"3 0 Q-2 5.5 3 11"};
    case ')': return {3,"0 0 Q5 5.5 0 11"};
    case '*': return {6,"0 2 6 4 M0 4 6 2 M3 0 3 6"};
    case ',': return {1,"1 9.5 0 12"};
    case ';': return {1,"1 3 1 3.4 M1 8.5 0 11"};
    case '=': return {6,"0 3.5 6 3.5 M0 6.5 6 6.5"};
    case '@': return {10,"7 4 7 8 Q10 8 10 5 Q10 0 5 0 Q0 0 0 5 Q0 10 5 10 7 10 M7 5.5 Q7 3 5 3 Q3 3 3 5.5 Q3 8 5 8 Q7 8 7 5.5"};
    case '[': return {3,"3 0 0 0 0 11 3 11"};
    case '\\': return {5,"0 -1 5 11"};
    case ']': return {3,"0 0 3 0 3 11 0 11"};
    case '^': return {6,"0 4 3 0 6 4"};
    case '`': return {1,"0 0 1 2"};
    case '{': return {4,"4 0 Q2 0 2 2 2 4 Q2 5.5 0 5.5 Q2 5.5 2 7 2 9 Q2 11 4 11"};
    case '|': return {0,"0 0 0 11"};
    case '}': return {4,"0 0 Q2 0 2 2 2 4 Q2 5.5 4 5.5 Q2 5.5 2 7 2 9 Q2 11 0 11"};
    case '~': return {7,"0 6 Q1 3 3.5 5 Q6 7 7 4"};
    default: return {6,"0 2 Q0 0 3 0 Q6 0 6 2 Q6 4 3 5 3 6 M3 9.5 3 10"};
    }
}

std::vector<unsigned char> raster(const char* path, int width, int height, float unit, float radius, float inset) {
    std::vector<unsigned char> coverage(width*height);
    auto stroke = [&](Point a, Point b) {
        float dx = b.x-a.x, dy = b.y-a.y;
        float length2 = std::max(.0001f,dx*dx+dy*dy);
        int x0 = std::max(0,int(std::min(a.x,b.x)-radius-1));
        int y0 = std::max(0,int(std::min(a.y,b.y)-radius-1));
        for (int y=y0;y<height && y<std::max(a.y,b.y)+radius+1;++y)
            for (int x=x0;x<width && x<std::max(a.x,b.x)+radius+1;++x) {
                float u = x+.5f-a.x, v = y+.5f-a.y;
                float t = std::clamp((u*dx+v*dy)/length2,0.f,1.f);
                float alpha = std::clamp(radius+.5f-std::hypot(u-t*dx,v-t*dy),0.f,1.f);
                auto& pixel = coverage[y*width+x];
                pixel = std::max(pixel,static_cast<unsigned char>(255*alpha));
            }
    };
    std::istringstream data(path);
    auto point = [&]() {
        float x=0, y=0;
        data >> x >> y;
        return Point{inset+x*unit,inset+y*unit};
    };
    auto last = point();
    while (data >> std::ws && !data.eof()) {
        if (data.peek() == 'M') {
            data.get();
            last = point();
        } else if (data.peek() == 'Q') {
            data.get();
            auto a = last, b = point(), c = point();
            for (int i=1;i<=8;++i) {
                float t = i/8.f, s = 1-t;
                Point p{s*s*a.x+2*s*t*b.x+t*t*c.x, s*s*a.y+2*s*t*b.y+t*t*c.y};
                stroke(last,p);
                last = p;
            }
        } else {
            auto p = point();
            stroke(last,p);
            last = p;
        }
    }
    return coverage;
}
}

Letter draw_letter(char c, int size, float scale) {
    auto g = glyph(c);
    Letter letter;
    float unit = size/10.f, radius = std::max(.75f,unit*(size >= 26 ? .90f : .66f));
    letter.advance = int(std::round((g.width+1.4f)*unit + 2*radius));
    letter.width = int(std::ceil((letter.advance+5)*scale));
    letter.height = int(std::ceil((int(size*1.16f + 2*radius)+5)*scale));
    // Never thin a stroke below about one output pixel.
    letter.coverage = raster(g.path,letter.width,letter.height,unit*scale,std::max(.55f,radius*scale),(2+radius)*scale);
    return letter;
}
}
