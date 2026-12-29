#pragma once
#include <SDL.h>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace sim::lab {
using Color = SDL_Color;
using Rect = SDL_Rect;
using Texture = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;

namespace palette {
inline constexpr Color ink{11,19,28,255}, panel{20,32,44,255}, raised{33,49,63,255};
inline constexpr Color light{237,244,246,255}, grey{162,184,198,255}, edge{53,74,88,255};
inline constexpr Color mint{75,238,199,255}, gold{255,198,80,255}, coral{255,112,90,255};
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
    void line(int x1, int y1, int x2, int y2, Color color);
    void circle(int x, int y, int radius, Color color);
    void triangle(SDL_Point a, SDL_Point b, SDL_Point c, Color color);
    void clip(const Rect* rect);
    int measure(std::string_view str, int size, int spacing = 0);
    void text(int x, int y, std::string_view str, int size, Color color, int spacing = 0);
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
}
