#pragma once
#include <SDL.h>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sim::lab {
using Color = SDL_Color;
using Rect = SDL_Rect;
using Texture = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;

namespace palette {
inline constexpr Color ink{10,10,10,255}, panel{21,21,21,255}, raised{38,38,38,255};
inline constexpr Color light{237,237,237,255}, grey{166,166,166,255}, edge{54,54,54,255};
inline constexpr Color mint{62,207,142,255}, gold{230,179,37,255}, coral{239,107,107,255};
}

std::string decimal_text(double value, int digits = 3);

class Canvas {
public:
    static constexpr int width = 1280, height = 800;
    explicit Canvas(SDL_Renderer* renderer);
    Texture texture(int width, int height, Uint32 format = SDL_PIXELFORMAT_RGBA32);
    void image(SDL_Texture* texture, Rect rect);
    void clear(Color color);
    void fill(Rect rect, Color color);
    void outline(Rect rect, Color color);
    void center(Rect rect, std::string_view label, int size, Color color);
    void button(Rect rect, std::string_view label, bool hovered = false, bool selected = false);
    void line(int x1, int y1, int x2, int y2, Color color);
    void circle(int x, int y, int radius, Color color);
    void triangle(SDL_Point a, SDL_Point b, SDL_Point c, Color color);
    void clip(const Rect* rect);
    int measure(std::string_view str, int size, int spacing = 0);
    void text(int x, int y, std::string_view str, int size, Color color, int spacing = 0);
    void fit(int x, int y, int width, std::string_view text, int size, Color color);
    void right(int x, int y, std::string_view str, int size, Color color, int spacing = 0);
    void present();
private:
    SDL_Renderer* renderer_;
    struct Letter {
        Texture texture{nullptr,SDL_DestroyTexture};
        int advance, width, height;
    };
    std::map<std::pair<char,int>,Letter> letters_;
    const Letter& letter(char c, int size);
};

// Hit targets come from the last draw. An open menu owns the pointer, so
// dismissing it cannot activate a control underneath it.
class Controls {
public:
    struct Item {
        std::string_view title, key;
        SDL_Scancode action = SDL_SCANCODE_UNKNOWN;
    };

    bool open = false;
    SDL_Point pointer{-1,-1};
    bool hovered(Rect box) const { return SDL_PointInRect(&pointer,&box); }
    void track(const SDL_Event& event);
    void clear() { targets_.clear(); }
    void bind(Rect box, SDL_Scancode action) { targets_.push_back({box,action}); }
    void button(Canvas& c, Rect box, std::string_view label, SDL_Scancode action, bool selected = false);
    void launcher(Canvas& c);
    void menu(Canvas& c, const std::vector<Item>& items, bool compact = false);
    static bool repeatable(SDL_Scancode code);
    bool key(SDL_Scancode code);
    SDL_Scancode click(SDL_Point point);
private:
    struct Target { Rect box; SDL_Scancode action; };
    std::vector<Target> targets_;
};
}
