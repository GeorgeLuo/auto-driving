#include "lab/desktop/canvas.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace sim::lab {
std::string decimal_text(double value, int digits) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(digits) << value;
    return out.str();
}

namespace {
// Original single-stroke lettering on a ten-unit cap height. A space
// separates coordinates, M lifts the pen and Q adds a quadratic curve.
// Rasterize only the glyph sizes actually displayed and cache the textures.
struct Glyph { int width; const char* path; };
Glyph glyph(char c) {
    switch (c) {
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

void check(int code) {
    if (code < 0) throw std::runtime_error(SDL_GetError());
}

std::vector<Color> raster(const char* path, int width, int height, float unit, float radius) {
    std::vector<Color> pixels(width*height, {255,255,255,0});
    auto stroke = [&](SDL_FPoint a, SDL_FPoint b) {
        float dx = b.x-a.x, dy = b.y-a.y;
        float length2 = std::max(.0001f,dx*dx+dy*dy);
        int x0 = std::max(0,int(std::min(a.x,b.x)-radius-1));
        int y0 = std::max(0,int(std::min(a.y,b.y)-radius-1));
        for (int y=y0;y<height && y<std::max(a.y,b.y)+radius+1;++y)
            for (int x=x0;x<width && x<std::max(a.x,b.x)+radius+1;++x) {
                float u = x+.5f-a.x, v = y+.5f-a.y;
                float t = std::clamp((u*dx+v*dy)/length2,0.f,1.f);
                float alpha = std::clamp(radius+.5f-std::hypot(u-t*dx,v-t*dy),0.f,1.f);
                auto& pixel = pixels[y*width+x];
                pixel.a = std::max(pixel.a,static_cast<Uint8>(255*alpha));
            }
    };
    std::istringstream data(path);
    auto point = [&]() {
        float x=0, y=0;
        data >> x >> y;
        return SDL_FPoint{2+radius+x*unit,2+radius+y*unit};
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
                SDL_FPoint p{s*s*a.x+2*s*t*b.x+t*t*c.x, s*s*a.y+2*s*t*b.y+t*t*c.y};
                stroke(last,p);
                last = p;
            }
        } else {
            auto p = point();
            stroke(last,p);
            last = p;
        }
    }
    return pixels;
}
}

Canvas::Canvas(SDL_Renderer* renderer) : renderer_(renderer) {
    check(SDL_RenderSetLogicalSize(renderer,width,height));
    check(SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND));
}

Texture Canvas::texture(int w, int h, Uint32 format) {
    Texture result(SDL_CreateTexture(renderer_,format,SDL_TEXTUREACCESS_STREAMING,w,h),SDL_DestroyTexture);
    if (!result) throw std::runtime_error(SDL_GetError());
    return result;
}

const Canvas::Letter& Canvas::letter(char c, int size) {
    auto [it,create] = letters_.try_emplace({c,size});
    auto& letter = it->second;
    if (create) {
        auto g = glyph(c);
        float unit = size/10.f, radius = std::max(.75f,unit*(size >= 26 ? .90f : .66f));
        letter.advance = int(std::round((g.width+1.4f)*unit + 2*radius));
        letter.width = letter.advance + 5;
        letter.height = int(size*1.16f + 2*radius) + 5;
        auto pixels = raster(g.path,letter.width,letter.height,unit,radius);
        letter.texture = texture(letter.width,letter.height);
        check(SDL_UpdateTexture(letter.texture.get(),nullptr,pixels.data(),letter.width*sizeof(Color)));
        check(SDL_SetTextureBlendMode(letter.texture.get(), SDL_BLENDMODE_BLEND));
    }
    return letter;
}

int Canvas::measure(std::string_view str, int size, int spacing) {
    int w = 0;
    for (char c : str) w += letter(c,size).advance + spacing;
    return w;
}
void Canvas::text(int x, int y, std::string_view str, int size, Color color, int spacing) {
    for (char c : str) {
        const auto& g = letter(c,size);
        if (c != ' ') {
            SDL_SetTextureColorMod(g.texture.get(),color.r,color.g,color.b);
            image(g.texture.get(),{x-2,y-2,g.width,g.height});
        }
        x += g.advance + spacing;
    }
}
void Canvas::fit(int x, int y, int width, std::string_view label, int size, Color color) {
    // Find a fitting prefix in one pass, even for a long recorded value.
    int available = width-measure("...",size);
    std::size_t prefix = 0;
    int used = 0;
    for (char ch : label) {
        used += letter(ch,size).advance;
        if (used <= available) ++prefix;
        if (used > width) {
            text(x,y,std::string(label.substr(0,prefix))+"...",size,color);
            return;
        }
    }
    text(x,y,label,size,color);
}
void Canvas::right(int x, int y, std::string_view str, int size, Color color, int spacing) {
    text(x-measure(str,size,spacing),y,str,size,color,spacing);
}
void Canvas::image(SDL_Texture* texture, Rect rect) {
    check(SDL_RenderCopy(renderer_,texture,nullptr,&rect));
}
void Canvas::clear(Color color) {
    SDL_SetRenderDrawColor(renderer_,color.r,color.g,color.b,color.a);
    check(SDL_RenderClear(renderer_));
}
void Canvas::fill(Rect rect, Color color) {
    SDL_SetRenderDrawColor(renderer_,color.r,color.g,color.b,color.a);
    check(SDL_RenderFillRect(renderer_,&rect));
}
void Canvas::outline(Rect rect, Color color) {
    SDL_SetRenderDrawColor(renderer_,color.r,color.g,color.b,color.a);
    check(SDL_RenderDrawRect(renderer_,&rect));
}
void Canvas::center(Rect rect, std::string_view label, int size, Color color) {
    text(rect.x+(rect.w-measure(label,size))/2,rect.y+(rect.h-size-2)/2,label,size,color);
}
void Canvas::button(Rect rect, std::string_view label, bool hovered, bool selected) {
    using namespace palette;
    fill(rect,hovered || selected ? raised : panel);
    outline(rect,hovered ? grey : selected ? light : edge);
    center(rect,label,13,light);
}
void Canvas::line(int x1, int y1, int x2, int y2, Color color) {
    SDL_SetRenderDrawColor(renderer_,color.r,color.g,color.b,color.a);
    check(SDL_RenderDrawLine(renderer_,x1,y1,x2,y2));
}
void Canvas::circle(int x, int y, int radius, Color color) {
    // Large custom footprints can span many screens at high magnification.
    if (x+radius < 0 || x-radius >= width) return;
    for (int i=std::max(-radius,-y);i<=std::min(radius,height-1-y);++i) {
        int half = int(std::sqrt(double(radius)*radius-double(i)*i));
        if (x+half >= 0 && x-half < width)
            line(std::max(0,x-half),y+i,std::min(width-1,x+half),y+i,color);
    }
}
void Canvas::triangle(SDL_Point a, SDL_Point b, SDL_Point c, Color color) {
    auto vertex = [&](SDL_Point p) { return SDL_Vertex{{float(p.x),float(p.y)},color,{}}; };
    SDL_Vertex vertices[] = {vertex(a),vertex(b),vertex(c)};
    check(SDL_RenderGeometry(renderer_,nullptr,vertices,3,nullptr,0));
}
void Canvas::clip(const Rect* rect) { check(SDL_RenderSetClipRect(renderer_,rect)); }
void Canvas::present() { SDL_RenderPresent(renderer_); }

void Controls::track(const SDL_Event& event) {
    if (event.type == SDL_MOUSEMOTION) pointer = {event.motion.x,event.motion.y};
    if (event.type == SDL_MOUSEBUTTONDOWN) pointer = {event.button.x,event.button.y};
    if (event.type == SDL_KEYDOWN || (event.type == SDL_WINDOWEVENT &&
        (event.window.event == SDL_WINDOWEVENT_LEAVE || event.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
         event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED))) pointer = {-1,-1};
}

void Controls::button(Canvas& c, Rect box, std::string_view label, SDL_Scancode action, bool selected) {
    c.button(box,label,hovered(box),selected);
    bind(box,action);
}

void Controls::launcher(Canvas& c) {
    button(c,{1056,20,144,40},"Controls",SDL_SCANCODE_F1,open);
}

void Controls::menu(Canvas& c, const std::vector<Item>& items, bool compact) {
    using namespace palette;
    clear();
    int y = 76;
    // Leave the current home selection visible below its shorter menu.
    const int stride = compact ? 206/std::max(1,int(items.size())) : 43;
    Rect popup{850,y-6,406,int(items.size())*stride+12};
    c.fill(popup,panel);
    c.outline(popup,edge);
    for (const auto& item : items) {
        Rect row{856,y,394,stride};
        bool enabled = item.action != SDL_SCANCODE_UNKNOWN;
        if (enabled) {
            if (hovered(row)) c.fill(row,raised);
            bind(row,item.action);
        }
        const int top = y+(stride-15)/2;
        c.text(868,top,item.title,13,enabled ? light : grey);
        c.right(1236,top,item.key,13,grey);
        y += stride;
    }
}

bool Controls::repeatable(SDL_Scancode code) {
    return code == SDL_SCANCODE_UP || code == SDL_SCANCODE_DOWN || code == SDL_SCANCODE_LEFT ||
           code == SDL_SCANCODE_RIGHT || code == SDL_SCANCODE_PAGEUP || code == SDL_SCANCODE_PAGEDOWN;
}

bool Controls::key(SDL_Scancode code) {
    if (code == SDL_SCANCODE_F1 || code == SDL_SCANCODE_SLASH) {
        open = !open;
        clear();
        return true;
    }
    if (!open) return false;
    open = false;
    clear();
    return code == SDL_SCANCODE_ESCAPE;
}

SDL_Scancode Controls::click(SDL_Point point) {
    for (auto target : targets_) {
        if (!SDL_PointInRect(&point,&target.box)) continue;
        // A menu action uses the same handler as its keyboard equivalent.
        // Esc on a menu row specifically means Home or Close.
        if (open) {
            open = false;
            clear();
        }
        return target.action;
    }
    return open ? SDL_SCANCODE_F1 : SDL_SCANCODE_UNKNOWN;
}
}
