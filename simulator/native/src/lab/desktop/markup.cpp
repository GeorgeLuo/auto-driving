#include "lab/desktop/markup.hpp"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace sim::lab {
namespace {
using namespace palette;
constexpr std::size_t max_items = 128, max_points = 4096, max_letters = 48;
constexpr int pen_radius = 2, font = 17;
constexpr Color colors[] = {coral, gold, mint, {117,184,255,255}, light};
constexpr Rect bar{0,692,1280,108};
enum Control { Pen, Label, Undo, Redo, Export, Hide, Close, Swatch };
struct Button { Rect box; const char* title; };
constexpr Button buttons[] = {
    {{142,706,86,40},"PEN"}, {{234,706,90,40},"TEXT"},
    {{568,706,82,40},"UNDO"}, {{656,706,82,40},"REDO"},
    {{766,706,112,40},"EXPORT"}, {{884,706,140,40},"HIDE  [TAB]"}, {{1030,706,108,40},"CLOSE"}
};
constexpr Rect swatches{346,706,200,40};

void stroke(Canvas& c, const std::vector<SDL_Point>& points, int radius, Color color) {
    // Filled segments keep their width when SDL downsizes the canvas.
    // Parallel one-pixel lines can vanish independently at fractional scales.
    auto a = points.front();
    const int width = 2*radius+1;
    for (auto b : points) {
        const int dx = b.x-a.x, dy = b.y-a.y;
        if (dx || dy) {
            const double scale = .5*width/std::hypot(dx,dy);
            auto edge = [&](SDL_Point p, double side) {
                return SDL_Point{p.x+int(std::lround(.5-side*dy)),
                                 p.y+int(std::lround(.5+side*dx))};
            };
            auto left = edge(a,scale), right = edge(b,-scale);
            c.triangle(left,edge(a,-scale),right,color);
            c.triangle(left,right,edge(b,scale),color);
        }
        // Bevel the corners of the cap at each join, including single taps.
        c.fill({b.x-radius,b.y-radius+1,width,width-2},color);
        c.fill({b.x-radius+1,b.y-radius,width-2,width},color);
        a = b;
    }
}

void label(Canvas& c, SDL_Point anchor, Color color, std::string_view text,
           std::size_t cursor = std::string_view::npos) {
    const bool empty = text.empty();
    auto display = empty ? std::string_view("Type a label") : text;
    int width = c.measure(display,font)+24;
    int x = std::min(anchor.x,Canvas::width-width), y = std::min(anchor.y,Canvas::height-36);
    c.fill({x,y,width,36},{8,16,24,233});
    c.fill({x,y,4,36},color);
    c.text(x+13,y+7,display,font,empty ? grey : color);
    if (cursor != std::string_view::npos)
        c.fill({x+11+c.measure(text.substr(0,cursor),font),y+6,2,24},light);
}
}

bool Markup::full() const {
    return visible_ >= max_items || points_ >= max_points;
}

bool Markup::has_text() const {
    return draft_ && draft_->text.find_first_not_of(' ') != std::string::npos;
}

bool Markup::enabled(int control) const {
    if (control == Undo) return visible_ || has_text();
    if (control == Redo) return visible_ < items_.size() && !has_text();
    return true;
}

void Markup::add(SDL_Point anchor, std::string text) {
    items_.resize(visible_); // Starting a new mark discards only the undone branch.
    items_.push_back({colors[color_],{anchor},std::move(text)});
    ++visible_;
    ++points_;
}

void Markup::extend(SDL_Point point) {
    point.x = std::clamp(point.x,0,Canvas::width-1);
    point.y = std::clamp(point.y,0,Canvas::height-1);
    auto& path = items_.back().points;
    auto last = path.back();
    if (point.x == last.x && point.y == last.y) return;
    if (path.size() > 1) {
        auto a = path[path.size()-2];
        int dx = last.x-a.x, dy = last.y-a.y;
        int u = point.x-last.x, v = point.y-last.y;
        if (dx*v == dy*u && dx*u+dy*v > 0) {
            path.back() = point;
            return;
        }
    }
    if (points_ < max_points) {
        path.push_back(point);
        ++points_;
    }
}

void Markup::finish() {
    drawing_ = false;
    if (has_text()) add(draft_->anchor,std::move(draft_->text));
    draft_.reset();
}

MarkupAction Markup::select(int control) {
    if (!enabled(control)) return MarkupAction::none;
    if (control == Hide) {
        hidden_ = !hidden_;
    } else if (control >= Swatch) {
        color_ = control-Swatch;
    } else {
        finish();
        switch (control) {
        case Pen: text_ = false; break;
        case Label: text_ = true; break;
        case Undo:
            points_ -= items_[--visible_].points.size();
            break;
        case Redo:
            points_ += items_[visible_++].points.size();
            break;
        case Export:
            hidden_ = false; // show success or failure even after a full-screen preview
            return MarkupAction::save;
        case Close: return MarkupAction::close;
        }
    }
    return MarkupAction::changed;
}

MarkupAction Markup::key(const SDL_KeyboardEvent& event) {
    const auto code = event.keysym.scancode;
    const auto mods = event.keysym.mod;
    if (mods & (KMOD_GUI | KMOD_CTRL)) {
        if (event.repeat) return MarkupAction::none;
        if (code == SDL_SCANCODE_S) return select(Export);
        if (code == SDL_SCANCODE_Y || (code == SDL_SCANCODE_Z && (mods & KMOD_SHIFT))) return select(Redo);
        if (code == SDL_SCANCODE_Z) return select(Undo);
        return MarkupAction::none;
    }
    if (code == SDL_SCANCODE_ESCAPE && !event.repeat) {
        if (!draft_) return MarkupAction::close;
        draft_.reset();
        return MarkupAction::changed;
    }
    if (code == SDL_SCANCODE_TAB && !event.repeat) return select(Hide);
    if (!draft_) {
        if (event.repeat) return MarkupAction::none;
        if (code == SDL_SCANCODE_P) return select(Pen);
        if (code == SDL_SCANCODE_T) return select(Label);
        if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_5)
            return select(Swatch+code-SDL_SCANCODE_1);
        return MarkupAction::none;
    }

    auto& text = draft_->text;
    auto& cursor = draft_->cursor;
    switch (code) {
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER: finish(); break;
    case SDL_SCANCODE_BACKSPACE: if (cursor) text.erase(--cursor,1); break;
    case SDL_SCANCODE_DELETE: text.erase(cursor,1); break;
    case SDL_SCANCODE_LEFT: if (cursor) --cursor; break;
    case SDL_SCANCODE_RIGHT: if (cursor < text.size()) ++cursor; break;
    case SDL_SCANCODE_HOME: cursor = 0; break;
    case SDL_SCANCODE_END: cursor = text.size(); break;
    default: return MarkupAction::none;
    }
    return MarkupAction::changed;
}

MarkupAction Markup::handle(const SDL_Event& event) {
    if (event.type == SDL_WINDOWEVENT) {
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            focused_ = drawing_ = false;
            pointer_ = {-1,-1};
        } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) focused_ = true;
    }
    if (!focused_) return MarkupAction::none;
    switch (event.type) {
    case SDL_KEYDOWN: return key(event.key);
    case SDL_TEXTINPUT:
        if (!draft_) break;
        for (char ch : event.text.text) {
            if (!ch || draft_->text.size() == max_letters) break;
            if (ch >= ' ' && ch <= '~') draft_->text.insert(draft_->cursor++,1,ch);
        }
        return MarkupAction::changed;
    case SDL_MOUSEBUTTONDOWN: {
        pointer_ = {event.button.x,event.button.y};
        if (event.button.button == SDL_BUTTON_RIGHT) return select(Hide);
        if (event.button.button != SDL_BUTTON_LEFT) break;
        drawing_ = false; // a second press supersedes any missing release
        if (!hidden_ && SDL_PointInRect(&pointer_,&bar)) {
            if (SDL_PointInRect(&pointer_,&swatches)) return select(Swatch+(pointer_.x-swatches.x)/40);
            for (int i=0;i<Swatch;++i)
                if (SDL_PointInRect(&pointer_,&buttons[i].box)) return select(i);
            break;
        }
        if (pointer_.x < 0 || pointer_.x >= Canvas::width || pointer_.y < 0 || pointer_.y >= Canvas::height)
            break;
        finish();
        if (full()) {
            hidden_ = false;
        } else if (text_) {
            draft_ = Draft{pointer_,{}};
        } else {
            add(pointer_);
            drawing_ = true;
        }
        return MarkupAction::changed;
    }
    case SDL_MOUSEMOTION:
        pointer_ = {event.motion.x,event.motion.y};
        if (!(event.motion.state & SDL_BUTTON_LMASK)) drawing_ = false;
        if (!drawing_) break;
        extend(pointer_);
        return MarkupAction::changed;
    case SDL_MOUSEBUTTONUP:
        if (!drawing_ || event.button.button != SDL_BUTTON_LEFT) break;
        extend({event.button.x,event.button.y});
        drawing_ = false;
        return MarkupAction::changed;
    }
    return MarkupAction::none;
}

void Markup::paint(Canvas& c) {
    for (std::size_t i=0;i<visible_;++i) {
        const auto& item = items_[i];
        if (item.text.empty()) {
            stroke(c,item.points,pen_radius+1,ink);
            stroke(c,item.points,pen_radius,item.color);
        } else label(c,item.points.front(),item.color,item.text);
    }
}

Json Markup::document() const {
    Json items = Json::array();
    for (std::size_t i=0;i<visible_;++i) {
        const auto& item = items_[i];
        auto color = item.color;
        Json row = {{"rgb",{color.r,color.g,color.b}}};
        if (item.text.empty()) {
            row["type"] = "stroke";
            row["width"] = 2*pen_radius+1;
            auto& points = row["points"] = Json::array();
            for (auto p : item.points) points.push_back({p.x,p.y});
        } else {
            auto p = item.points.front();
            row.update({{"type","text"},{"text",item.text},{"x",p.x},{"y",p.y},{"size",font}});
        }
        items.push_back(std::move(row));
    }
    return {{"items",std::move(items)}};
}

void Markup::tools(Canvas& c, std::string_view status) {
    if (draft_) label(c,draft_->anchor,colors[color_],draft_->text,draft_->cursor);
    if (hidden_) return;

    c.fill({0,bar.y-5,bar.w,5},{0,0,0,72});
    c.fill(bar,panel);
    c.fill({0,bar.y,bar.w,2},edge);
    c.text(27,716,"MARKS",11,grey,1);
    c.text(27,741,std::to_string(visible_)+"/"+std::to_string(max_items),13,light);
    c.fill({118,710,1,65},edge);
    c.fill({1161,710,1,65},edge);
    c.text(1180,716,"F2",12,mint,1);
    c.text(1180,741,"TOGGLE",11,grey);
    for (int x : {338,554,752}) c.fill({x,710,1,32},edge);
    for (int i=0;i<Swatch;++i) {
        const auto& [r,title] = buttons[i];
        bool selected = i == (text_ ? Label : Pen);
        bool active = enabled(i);
        bool hover = active && SDL_PointInRect(&pointer_,&r);
        Color bg = i == Export ? mint : selected ? Color{24,74,76,255} : hover ? edge : raised;
        Color fg = i == Export ? ink : selected ? mint : active ? light : grey;
        c.fill(r,active ? bg : panel);
        if (hover || selected) c.fill({r.x,r.y+r.h-3,r.w,3},selected ? mint : light);
        int icon = (i == Pen || i == Label || i == Export || i == Close) ? 22 : 0;
        int x = r.x+(r.w-icon-c.measure(title,13))/2, y = r.y+20;
        if (i == Pen) {
            for (int k=0;k<4;++k) c.line(x+1+k,y+4,x+11+k,y-6,fg);
            c.triangle({x+1,y+4},{x+5,y+4},{x,y+8},fg);
            c.line(x+13,y-8,x+16,y-8,fg);
        } else if (i == Label) {
            c.fill({x,y-8,15,3},fg);
            c.fill({x+6,y-8,3,17},fg);
        } else if (i == Export) {
            c.fill({x+6,y-8,3,11},fg);
            c.triangle({x+2,y-1},{x+13,y-1},{x+7,y+5},fg);
            c.fill({x,y+7,15,2},fg);
        } else if (i == Close) {
            for (int k=0;k<2;++k) {
                c.line(x+k,y-6,x+12+k,y+6,fg);
                c.line(x+k,y+6,x+12+k,y-6,fg);
            }
        }
        c.text(x+icon,y-7,title,13,fg);
    }
    for (int i=0;i<int(std::size(colors));++i) {
        int x = swatches.x+40*i+20, y = swatches.y+20;
        Rect hit{x-20,y-20,40,40};
        if (i == color_ || SDL_PointInRect(&pointer_,&hit)) {
            c.circle(x,y,17,i == color_ ? light : grey);
            c.circle(x,y,15,panel);
        }
        c.circle(x,y,12,colors[i]);
        if (i == color_) {
            for (int k=0;k<3;++k) {
                c.line(x-6,y-1+k,x-2,y+3+k,ink);
                c.line(x-2,y+3+k,x+6,y-5+k,ink);
            }
        }
    }

    c.text(144,758,"FEEDBACK",12,mint,1);
    if (full()) c.text(260,758,"Limit reached. Undo a mark to continue.",12,gold);
    else if (draft_) {
        auto count = std::to_string(draft_->text.size())+"/"+std::to_string(max_letters);
        c.text(260,758,"Enter  Place     Esc  Cancel     ASCII  "+count,12,light);
    } else {
        c.text(260,758,text_ ? "Click for a label" : "Drag to draw",12,light);
        c.text(430,758,"P  Pen     T  Text     1-5  Color",12,grey);
    }
    if (!status.empty())
        c.right(1136,758,status,12,status.find("FAILED") == std::string_view::npos ? mint : coral);
    else c.right(1136,758,draft_ ? "Ctrl/Cmd+S  Place and export" : "Ctrl/Cmd+S  Export     Esc  Close",12,grey);
}
}
