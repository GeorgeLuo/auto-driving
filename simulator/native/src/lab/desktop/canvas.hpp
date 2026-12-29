#pragma once
#include <SDL.h>
#include <map>
#include <memory>
#include <string_view>

namespace sim::lab {
using Color = SDL_Color;
using Rect = SDL_Rect;
using Texture = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;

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
