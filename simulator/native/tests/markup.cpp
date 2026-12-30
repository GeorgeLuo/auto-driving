#include "lab/desktop/markup.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
using Action = MarkupAction;
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

Action key(Markup& m, SDL_Scancode code, Uint16 mods = 0, bool repeat = false) {
    SDL_Event e{};
    e.type = SDL_KEYDOWN;
    e.key.keysym.scancode = code;
    e.key.keysym.mod = mods;
    e.key.repeat = repeat;
    return m.handle(e);
}

void type(Markup& m, std::string_view text) {
    SDL_Event e{};
    e.type = SDL_TEXTINPUT;
    check(text.size() < sizeof e.text.text,"Invalid test string");
    std::copy(text.begin(),text.end(),e.text.text);
    m.handle(e);
}

Action button(Markup& m, int x, int y, Uint32 event = SDL_MOUSEBUTTONDOWN, Uint8 which = SDL_BUTTON_LEFT) {
    SDL_Event e{};
    e.type = event;
    e.button.button = which;
    e.button.x = x;
    e.button.y = y;
    return m.handle(e);
}

void move(Markup& m, int x, int y, Uint32 state = SDL_BUTTON_LMASK) {
    SDL_Event e{};
    e.type = SDL_MOUSEMOTION;
    e.motion.state = state;
    e.motion.x = x;
    e.motion.y = y;
    m.handle(e);
}

void strokes() {
    Markup m;
    const auto clean = m.document();
    check(clean == Json{{"items",Json::array()}},"New view has marks");
    button(m,-1,20);
    button(m,1280,20);
    button(m,400,800);
    button(m,200,760);
    move(m,42,42);
    check(m.document() == clean,"Toolbar or letterbox added ink");
    button(m,446,726);
    button(m,0,0);
    move(m,100,100);
    move(m,200,200);
    move(m,100,100);
    button(m,1350,-10,SDL_MOUSEBUTTONUP);
    auto stroke = m.document();
    const auto& row = stroke.at("items").at(0);
    check(row.at("type") == "stroke" && row.at("width") == 5 &&
          row.at("rgb") == Json{75,238,199} &&
          row.at("points") == Json{{0,0},{200,200},{100,100},{1279,0}},"Stroke path, color or clipping");
    check(key(m,SDL_SCANCODE_Z,KMOD_CTRL) == Action::changed && m.document() == clean,"Undo");
    key(m,SDL_SCANCODE_Z,KMOD_GUI|KMOD_SHIFT);
    check(m.document() == stroke,"Command-shift redo");
    button(m,609,726);
    check(m.document() == clean,"Undo button");
    button(m,697,726);
    check(m.document() == stroke,"Redo button");
    key(m,SDL_SCANCODE_Z,KMOD_GUI);
    key(m,SDL_SCANCODE_Y,KMOD_CTRL);
    check(m.document() == stroke,"Control-Y redo");
    button(m,954,726);
    button(m,822,726); // formerly the export button
    button(m,822,726,SDL_MOUSEBUTTONUP);
    check(m.document().at("items").at(1).at("points") == Json{{822,726}},"Hidden toolbar intercepted a dot");
    button(m,300,10,SDL_MOUSEBUTTONDOWN,SDL_BUTTON_RIGHT);
    check(button(m,822,726) == Action::save && button(m,1084,726) == Action::close,"Toolbar actions");
}

void labels() {
    Markup m;
    button(m,279,726);
    button(m,100,150);
    type(m,"discard");
    check(button(m,697,726) == Action::none,"Disabled redo acted on an open draft");
    check(m.document().at("items").empty(),"Draft leaked");
    check(key(m,SDL_SCANCODE_ESCAPE) == Action::changed,"Cancel text");
    button(m,1279,799);
    check(key(m,SDL_SCANCODE_TAB) == Action::changed,"Hide dock for edge label");
    button(m,1279,799);
    key(m,SDL_SCANCODE_TAB);
    type(m,"Map!X");
    key(m,SDL_SCANCODE_LEFT);
    key(m,SDL_SCANCODE_DELETE);
    key(m,SDL_SCANCODE_BACKSPACE);
    type(m," (A-2): 3.5?");
    key(m,SDL_SCANCODE_HOME);
    type(m,"#");
    key(m,SDL_SCANCODE_END);
    type(m,"!");
    button(m,406,726);
    key(m,SDL_SCANCODE_TAB);
    check(key(m,SDL_SCANCODE_S,KMOD_GUI) == Action::save,"Command-S");
    auto saved = m.document();
    check(saved.at("items").size() == 1 && saved.at("items").at(0) ==
          Json{{"type","text"},{"x",1279},{"y",799},{"text","#Map (A-2): 3.5?!"},
               {"size",17},{"rgb",{255,198,80}}},"Incorrect saved label");
    key(m,SDL_SCANCODE_Z,KMOD_CTRL);
    check(m.document().at("items").empty(),"Undone label leaked");
    button(m,12,30);
    type(m,"New");
    key(m,SDL_SCANCODE_RETURN);
    key(m,SDL_SCANCODE_Y,KMOD_CTRL);
    check(m.document().at("items").size() == 1 && m.document().dump().find("Map") == std::string::npos,
          "New edit did not replace redo history");
    button(m,400,100);
    type(m,"Keep case.");
    button(m,185,726);
    check(m.document().at("items").at(1).at("text") == "Keep case.","Tool change lost text");
    check(key(m,SDL_SCANCODE_S,KMOD_CTRL) == Action::save &&
          key(m,SDL_SCANCODE_S,KMOD_CTRL,true) == Action::none,"Repeated export");
    check(key(m,SDL_SCANCODE_ESCAPE) == Action::close,"Escape outside text");
}

void focus() {
    Markup m;
    button(m,100,100);
    auto dot = m.document();
    SDL_Event e{};
    e.type = SDL_WINDOWEVENT;
    e.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    m.handle(e);
    button(m,0,0);
    e.window.event = SDL_WINDOWEVENT_FOCUS_GAINED;
    m.handle(e);
    move(m,300,300);
    button(m,400,400,SDL_MOUSEBUTTONUP);
    e.type = SDL_KEYUP;
    e.key.keysym.scancode = SDL_SCANCODE_Z;
    e.key.keysym.mod = KMOD_CTRL;
    check(m.handle(e) == Action::none && m.document() == dot,"Stale pointer or key after focus loss");
    button(m,10,10);
    move(m,12,12,0);
    move(m,20,20);
    check(m.document().at("items").at(1).at("points").size() == 1,"Missed button release");
}

void limits() {
    Markup m;
    key(m,SDL_SCANCODE_T);
    button(m,1,2);
    for (int i=0;i<5;++i) type(m,"abcdefghijklmnopqrst");
    key(m,SDL_SCANCODE_RETURN);
    check(m.document().at("items").at(0).at("text").get<std::string>().size() == 48,"Label bound");
    key(m,SDL_SCANCODE_P);
    for (int i=0;i<256;++i) button(m,i,10);
    check(m.document().at("items").size() == 128,"Item bound");
    key(m,SDL_SCANCODE_Z,KMOD_CTRL);
    button(m,800,40);
    check(m.document().at("items").back().at("points") == Json{{800,40}},"Undo did not reclaim space");
    Markup long_stroke;
    button(long_stroke,10,10);
    for (int i=0;i<5000;++i) move(long_stroke,10+i%2,100);
    check(long_stroke.document().at("items").at(0).at("points").size() == 4096,"Point bound");
}

void scaled_strokes() {
    // SDL's software renderer can drop thin line primitives at fractional
    // scale. Check the actual ink between sparse pointer events, not just
    // that the screen and saved pixels agree with each other.
    std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)> screen(
        SDL_CreateRGBSurfaceWithFormat(0,800,500,32,SDL_PIXELFORMAT_RGBA32),SDL_FreeSurface);
    check(bool(screen),SDL_GetError());
    std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> renderer(
        SDL_CreateSoftwareRenderer(screen.get()),SDL_DestroyRenderer);
    check(bool(renderer),SDL_GetError());
    Canvas c(renderer.get());
    Markup m;
    button(m,80,80);
    move(m,880,480);
    move(m,880,640);
    button(m,80,640,SDL_MOUSEBUTTONUP);
    button(m,80,160);
    c.clear(palette::light);
    m.paint(c);
    c.present();
    auto ink = [&](int x, int y) {
        for (int j=y-1;j<=y+1;++j) {
            for (int i=x-1;i<=x+1;++i) {
                auto p = static_cast<const Uint8*>(screen->pixels)+screen->pitch*j+4*i;
                if (p[0] == palette::coral.r && p[1] == palette::coral.g && p[2] == palette::coral.b)
                    return true;
            }
        }
        return false;
    };
    for (int x=50;x<=550;++x)
        check(ink(x,50+(x-50)/2) && ink(x,400),"Broken scaled stroke");
    for (int y=300;y<=400;++y) check(ink(550,y),"Missing vertical stroke");
    check(ink(50,100),"Missing scaled dot");
}

void pixels() {
    std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)> screen(
        SDL_CreateRGBSurfaceWithFormat(0,Canvas::width,Canvas::height,32,SDL_PIXELFORMAT_RGBA32),SDL_FreeSurface);
    check(bool(screen),SDL_GetError());
    std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> renderer(
        SDL_CreateSoftwareRenderer(screen.get()),SDL_DestroyRenderer);
    check(bool(renderer),SDL_GetError());
    Canvas c(renderer.get());
    auto pixel = [&](int x, int y, Color color) {
        auto p = static_cast<const Uint8*>(screen->pixels)+screen->pitch*y+4*x;
        return p[0] == color.r && p[1] == color.g && p[2] == color.b;
    };
    Markup m;
    button(m,1,30);
    button(m,700,30,SDL_MOUSEBUTTONUP);
    button(m,279,726);
    button(m,1279,799);
    check(key(m,SDL_SCANCODE_TAB) == Action::changed,"Hide dock for edge label");
    button(m,1279,799);
    key(m,SDL_SCANCODE_TAB);
    type(m,"Test");
    c.clear(palette::light);
    m.paint(c);
    c.present();
    check(pixel(350,30,palette::coral) && pixel(350,34,palette::light),"Sparse drag or stroke width");
    check(pixel(810,726,palette::light) && pixel(1277,790,palette::light),"Editor chrome leaked into export");
    m.tools(c,"");
    c.present();
    check(!pixel(810,726,palette::light) && !pixel(1277,790,palette::light),"Missing toolbar or draft");
    key(m,SDL_SCANCODE_RETURN);
    key(m,SDL_SCANCODE_TAB);
    c.clear(palette::light);
    m.paint(c);
    m.tools(c,"SAVED");
    c.present();
    check(pixel(810,726,palette::light) && !pixel(1277,790,palette::light),"Preview or edge label");
}
}

int main() {
    try {
        strokes();
        labels();
        focus();
        limits();
        pixels();
        scaled_strokes();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
