#include "lab/desktop/feedback.hpp"
#include "lab/desktop/feedback_image.hpp"
#include "lab/desktop/markup.hpp"
#include "lab/files.hpp"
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

SDL_Event keystroke(SDL_Scancode code, Uint16 mods = 0, bool repeat = false) {
    SDL_Event e{};
    e.type = SDL_KEYDOWN;
    e.key.keysym.scancode = code;
    e.key.keysym.mod = mods;
    e.key.repeat = repeat;
    return e;
}

Action key(Markup& m, SDL_Scancode code, Uint16 mods = 0, bool repeat = false) {
    return m.handle(keystroke(code,mods,repeat));
}

void type(Markup& m, std::string_view text) {
    SDL_Event e{};
    e.type = SDL_TEXTINPUT;
    check(text.size() < sizeof e.text.text,"Invalid test string");
    std::copy(text.begin(),text.end(),e.text.text);
    m.handle(e);
}

SDL_Event mouse(int x, int y, Uint32 event = SDL_MOUSEBUTTONDOWN, Uint8 which = SDL_BUTTON_LEFT) {
    SDL_Event e{};
    e.type = event;
    e.button.button = which;
    e.button.x = x;
    e.button.y = y;
    return e;
}

Action button(Markup& m, int x, int y, Uint32 event = SDL_MOUSEBUTTONDOWN, Uint8 which = SDL_BUTTON_LEFT) {
    return m.handle(mouse(x,y,event,which));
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
    button(m,1232,40); // open the tool selector
    check(button(m,1101,180) == Action::none && button(m,1201,180) == Action::none,"Empty undo or redo");
    button(m,1048,70); // padding
    move(m,42,42);
    check(m.document() == clean,"Flyout or letterbox added ink");
    button(m,1151,138); // mint
    button(m,0,0);
    move(m,100,100);
    move(m,200,200);
    move(m,100,100);
    button(m,1350,-10,SDL_MOUSEBUTTONUP);
    auto stroke = m.document();
    const auto& row = stroke.at("items").at(0);
    check(row.at("type") == "stroke" && row.at("width") == 5 &&
          row.at("rgb") == Json{palette::mint.r,palette::mint.g,palette::mint.b} &&
          row.at("points") == Json{{0,0},{200,200},{100,100},{1279,0}},"Stroke path, color or clipping");
    check(key(m,SDL_SCANCODE_Z,KMOD_CTRL) == Action::changed && m.document() == clean,"Undo");
    key(m,SDL_SCANCODE_Z,KMOD_GUI|KMOD_SHIFT);
    check(m.document() == stroke,"Command-shift redo");
    button(m,1232,40);
    button(m,1101,180);
    check(m.document() == clean,"Undo button");
    button(m,1201,180);
    check(m.document() == stroke,"Redo button");
    key(m,SDL_SCANCODE_Z,KMOD_GUI);
    key(m,SDL_SCANCODE_Y,KMOD_CTRL);
    check(m.document() == stroke,"Control-Y redo");
    button(m,1201,220); // Hide
    key(m,SDL_SCANCODE_2);
    button(m,1232,40);
    button(m,1232,40,SDL_MOUSEBUTTONUP);
    const auto dot = m.document().at("items").at(1);
    check(dot.at("points") == Json{{1232,40}} && dot.at("rgb") == Json{palette::gold.r,palette::gold.g,palette::gold.b},
          "Hidden selector intercepted a dot or ink shortcut");
    button(m,300,10,SDL_MOUSEBUTTONDOWN,SDL_BUTTON_RIGHT);
    button(m,1232,40);
    check(button(m,1201,260) == Action::save,"Flyout save");
    button(m,1232,40);
    check(button(m,1101,260) == Action::close,"Flyout close");
}

void coverage() {
    Markup m;
    button(m,200,760);
    button(m,1255,768,SDL_MOUSEBUTTONUP);
    button(m,1232,40);
    button(m,1101,220); // move left
    button(m,1232,40);
    button(m,1232,40,SDL_MOUSEBUTTONUP);
    button(m,78,40);
    button(m,179,96); // Text in the left flyout
    button(m,1232,40);
    type(m,"Right");
    key(m,SDL_SCANCODE_RETURN);
    button(m,78,40);
    button(m,79,220); // move right
    button(m,78,40);
    type(m,"Left");
    key(m,SDL_SCANCODE_RETURN);
    auto items = m.document().at("items");
    check(items.size() == 4 && items[0].at("points") == Json{{200,760},{1255,768}} &&
          items[1].at("points") == Json{{1232,40}},"Cannot draw under editor controls");
    check(items[2].at("x") == 1232 && items[2].at("text") == "Right" &&
          items[3].at("x") == 78 && items[3].at("text") == "Left","Corner labels");
}

void labels() {
    Markup m;
    button(m,1232,40);
    button(m,1201,96);
    button(m,100,150);
    type(m,"discard");
    check(key(m,SDL_SCANCODE_RETURN,0,true) == Action::none,"Repeated Enter placed a label");
    button(m,1232,40);
    check(button(m,1201,180) == Action::none,"Disabled redo acted on an open draft");
    check(m.document().at("items").empty(),"Draft leaked");
    check(key(m,SDL_SCANCODE_ESCAPE) == Action::changed,"Cancel text");
    button(m,1279,799);
    type(m,"Map!X");
    key(m,SDL_SCANCODE_LEFT);
    key(m,SDL_SCANCODE_DELETE);
    key(m,SDL_SCANCODE_BACKSPACE);
    type(m," (A-2): 3.5?");
    key(m,SDL_SCANCODE_HOME);
    type(m,"#");
    key(m,SDL_SCANCODE_END);
    type(m,"!");
    button(m,1232,40);
    button(m,1111,138);
    key(m,SDL_SCANCODE_TAB);
    check(key(m,SDL_SCANCODE_S,KMOD_GUI) == Action::save,"Command-S");
    auto saved = m.document();
    check(saved.at("items").size() == 1 && saved.at("items").at(0) ==
          Json{{"type","text"},{"x",1279},{"y",799},{"text","#Map (A-2): 3.5?!"},
               {"size",17},{"rgb",{palette::gold.r,palette::gold.g,palette::gold.b}}},"Incorrect saved label");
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
    button(m,1232,40);
    button(m,1101,96);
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
    check(key(m,SDL_SCANCODE_S,KMOD_CTRL) == Action::none,"Saved without focus");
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

    // A resize keeps input in logical coordinates. Cross a complete control
    // while dragging, then open the flyout at the same scale.
    button(m,80,160,SDL_MOUSEBUTTONUP);
    SDL_Event resize{};
    resize.type = SDL_WINDOWEVENT;
    resize.window.event = SDL_WINDOWEVENT_SIZE_CHANGED;
    resize.window.data1 = screen->w;
    resize.window.data2 = screen->h;
    m.handle(resize);
    button(m,1000,40);
    move(m,1270,40);
    c.clear(palette::light);
    m.paint(c);
    m.tools(c);
    c.present();
    check(ink(770,25),"Scaled stroke covered by selector");
    button(m,1270,40,SDL_MOUSEBUTTONUP);
    button(m,1232,40);
    m.tools(c);
    c.present();
    check(ink(669,86),"Scaled swatch misaligned");
}

void reports(SDL_Renderer* renderer, Canvas& c) {
    namespace fs = std::filesystem;
    RecordingOutput work(fs::temp_directory_path()/new_epoch());
    Feedback editor(renderer);
    auto send = [&](SDL_Event e) { check(editor.handle(e,30),"Editor event escaped"); };
    auto draw = [&](bool fail = false) {
        c.clear(palette::light);
        editor.button(c);
        editor.draw(c,30,work.directory(),[&](const fs::path&) {
            if (fail) throw std::runtime_error("Test write failure");
            return Json::object();
        });
        return feedback_pixels(renderer).rgb;
    };
    auto indicator = [&](const auto& pixels, std::string_view title, Color color) {
        int x = 1148-8-(c.measure(title,13)+40)+15;
        auto i = 3*(40*Canvas::width+x);
        return pixels[i] == color.r && pixels[i+1] == color.g && pixels[i+2] == color.b;
    };

    c.clear(palette::light);
    const auto clean = feedback_pixels(renderer).rgb;
    editor.button(c);
    check(feedback_pixels(renderer).rgb != clean,"Missing inactive trigger");
    check(!editor.handle(mouse(1207,40),30),"Trigger too wide");
    send(mouse(1208,20));
    SDL_Event focus{};
    focus.type = SDL_WINDOWEVENT;
    focus.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    send(focus);
    send(keystroke(SDL_SCANCODE_F2));
    focus.window.event = SDL_WINDOWEVENT_FOCUS_GAINED;
    send(focus);
    send(keystroke(SDL_SCANCODE_F2,0,true));
    check(editor.active(),"Click entry, unfocused or repeated shortcut");
    send(mouse(736,630));
    send(mouse(800,615,SDL_MOUSEBUTTONUP));
    send(keystroke(SDL_SCANCODE_T));
    send(mouse(426,613));
    SDL_Event text{};
    text.type = SDL_TEXTINPUT;
    SDL_strlcpy(text.text.text,"Edit",sizeof text.text.text);
    send(text);
    send(keystroke(SDL_SCANCODE_TAB));
    const auto preview = draw();
    send(keystroke(SDL_SCANCODE_TAB));
    send(mouse(1232,40));
    send(mouse(1201,260)); // Save with a live draft
    check(editor.saving(),"Save request");
    auto failure = draw(true);
    check(editor.active() && !editor.saving() && fs::is_empty(work.directory()) &&
          indicator(failure,"Save failed",palette::coral),"Failed save state or partial output");

    send(keystroke(SDL_SCANCODE_TAB));
    check(draw() == preview,"Retry changed the preview");
    send(keystroke(SDL_SCANCODE_S,KMOD_CTRL));
    auto success = draw();
    check(indicator(success,"Saved",palette::mint),"Missing saved indicator after preview");
    auto it = fs::directory_iterator(work.directory());
    check(it != fs::directory_iterator(),"Missing export");
    auto dir = it->path();
    check(++it == fs::directory_iterator(),"Extra export");
    check(read_feedback_png(dir/"view.png").rgb == clean && preview != clean &&
          read_feedback_png(dir/"annotated.png").rgb == preview,"Controls in export or mismatched pair");
    auto doc = read_json(dir/"report.json");
    const auto& items = doc.at("annotations").at("items");
    const auto& rows = doc.at("timeline").at("entries");
    check(items.size() == 2 && items[1].at("text") == "Edit" && items[1].at("x") == 426 &&
          items[1].at("y") == 613,"Failed save lost the edit");
    check(rows.size() >= 2 && rows[rows.size()-2].at("action") == "feedback-export-failed" &&
          rows.back().at("action") == "feedback-export" && rows.dump().find("Edit") == std::string::npos,
          "Export chronology or draft in history");
    send(keystroke(SDL_SCANCODE_ESCAPE));
    check(!editor.active(),"Escape did not leave editor");
    send(keystroke(SDL_SCANCODE_F,KMOD_GUI|KMOD_SHIFT));
    check(editor.active(),"Command shortcut");
    send(keystroke(SDL_SCANCODE_F2));
    check(!editor.active(),"F2 did not leave editor");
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
    button(m,1232,40);
    button(m,1201,96);
    button(m,1279,799);
    type(m,"Test");
    c.clear(palette::light);
    m.paint(c);
    c.present();
    check(pixel(350,30,palette::coral) && pixel(350,34,palette::light),"Sparse drag or stroke width");
    check(pixel(1154,25,palette::light) && pixel(1277,790,palette::light),"Editor chrome leaked into export");
    m.tools(c);
    c.present();
    check(!pixel(1154,25,palette::light) && !pixel(1277,790,palette::light),"Missing selector or draft");
    check(pixel(1071,138,palette::light) && pixel(810,726,palette::light),"Unexpected dock or open flyout");
    key(m,SDL_SCANCODE_RETURN);
    key(m,SDL_SCANCODE_TAB);
    c.clear(palette::light);
    m.paint(c);
    m.tools(c,MarkupStatus::saved);
    c.present();
    check(pixel(1154,25,palette::light) && !pixel(1277,790,palette::light),"Preview or edge label");
    reports(renderer.get(),c);
}
}

int main() {
    try {
        strokes();
        coverage();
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
