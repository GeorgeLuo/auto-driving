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

// All controls share the flyout's horizontal origin, including hit tests.
constexpr int margin = 24;
// Even expanded, the right flyout stays inside the driving sidebar.
constexpr Rect flyout{0,68,210,220}, swatches{5,118,200,40};
constexpr int swatch_width = swatches.w/std::size(colors);
enum Control { Pen, Label, Undo, Redo, Move, Hide, Close, Export, Swatch };
struct Button { Rect box; const char* title; const char* hint = ""; };
constexpr Button buttons[] = {
    {{8,78,94,36},"Pen","P"},       {{108,78,94,36},"Text","T"},
    {{8,162,94,36},"Undo"},         {{108,162,94,36},"Redo"},
    {{8,202,94,36},"Move"},         {{108,202,94,36},"Hide","Tab"},
    {{8,242,94,36},"Close","F2"},   {{108,242,94,36},"Save"}
};
static_assert(std::size(buttons) == Swatch);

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
    c.fill({x,y,width,36},{ink.r,ink.g,ink.b,233});
    c.fill({x,y,4,36},color);
    c.text(x+13,y+7,display,font,empty ? grey : color);
    if (cursor != std::string_view::npos)
        c.fill({x+11+c.measure(text.substr(0,cursor),font),y+6,2,24},light);
}
}

Rect Markup::place(Rect box) const {
    box.x += left_ ? margin : Canvas::width-margin-flyout.w;
    return box;
}

Rect Markup::selector() const {
    constexpr int width = 108;
    return place({left_ ? 0 : flyout.w-width,20,width,40});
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
    if (control == Move || control == Hide) {
        expanded_ = false;
        if (control == Move) left_ = !left_;
        else hidden_ = !hidden_;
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
            expanded_ = hidden_ = false; // show success or failure even after a full-screen preview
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
    case SDL_SCANCODE_KP_ENTER:
        if (event.repeat) return MarkupAction::none;
        finish();
        break;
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
        else if (event.window.event == SDL_WINDOWEVENT_LEAVE ||
                 event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) pointer_ = {-1,-1};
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
        if (pointer_.x < 0 || pointer_.x >= Canvas::width || pointer_.y < 0 || pointer_.y >= Canvas::height)
            break;
        auto hit = [&](Rect box) { return SDL_PointInRect(&pointer_,&box); };
        if (!hidden_ && hit(selector())) {
            expanded_ = !expanded_;
            return MarkupAction::changed;
        }
        if (expanded_ && hit(place(flyout))) {
            auto row = place(swatches);
            if (hit(row)) return select(Swatch+(pointer_.x-row.x)/swatch_width);
            for (int i=0;i<Swatch;++i)
                if (hit(place(buttons[i].box))) return select(i);
            break; // panel padding
        }
        // A press outside the tools starts the mark on the very same event.
        expanded_ = false;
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

void Markup::tools(Canvas& c, MarkupStatus status) {
    // Preview the prospective export without committing or cancelling the draft.
    if (draft_ && (!hidden_ || has_text()))
        label(c,draft_->anchor,colors[color_],draft_->text,hidden_ ? std::string_view::npos : draft_->cursor);
    if (hidden_ || drawing_) return;

    auto r = selector();
    c.button(r,"",SDL_PointInRect(&pointer_,&r),expanded_);
    const int y = r.y+r.h/2, arrow = r.x+r.w-18, sign = expanded_ ? -1 : 1;
    c.circle(r.x+17,y,6,colors[color_]);
    c.text(r.x+32,y-8,text_ ? "Text" : "Pen",14,light);
    c.triangle({arrow-6,y-3*sign},{arrow+6,y-3*sign},{arrow,y+4*sign},light);

    if (status != MarkupStatus::none || full()) {
        const bool failed = status == MarkupStatus::failed, saved = status == MarkupStatus::saved;
        const char* title = failed ? "Save failed" : saved ? "Saved" : "Limit reached";
        const int w = c.measure(title,13)+40;
        const int x = left_ ? r.x+r.w+8 : r.x-w-8;
        c.fill({x,r.y,w,r.h},panel);
        c.outline({x,r.y,w,r.h},edge);
        c.circle(x+15,y,4,failed ? coral : saved ? mint : gold);
        c.text(x+28,y-8,title,13,light);
    }
    if (!expanded_) return;

    c.fill(place(flyout),panel);
    c.outline(place(flyout),edge);
    for (int i=0;i<Swatch;++i) {
        auto box = place(buttons[i].box);
        bool selected = i == (text_ ? Label : Pen);
        bool active = enabled(i);
        bool hover = active && SDL_PointInRect(&pointer_,&box);
        if (i == Export) {
            c.fill(box,hover ? grey : light);
            c.center(box,buttons[i].title,13,ink);
            continue;
        }
        if (selected || hover || (active && (i == Undo || i == Redo))) c.fill(box,hover ? edge : raised);
        if (selected) c.fill({box.x,box.y,3,box.h},colors[color_]);
        c.text(box.x+8,box.y+10,buttons[i].title,13,active ? light : grey);
        // P and T are characters while the label owns keyboard input.
        if (!draft_ || (i != Pen && i != Label))
            c.right(box.x+box.w-7,box.y+11,buttons[i].hint,11,grey);
        if (i == Move) {
            const int x = box.x+box.w-19, mid = box.y+box.h/2, dir = left_ ? 1 : -1;
            c.fill({x-6,mid-1,12,2},light);
            c.triangle({x+9*dir,mid},{x+2*dir,mid-6},{x+2*dir,mid+6},light);
        }
    }
    auto row = place(swatches);
    for (int i=0;i<int(std::size(colors));++i) {
        Rect hit{row.x+i*swatch_width,row.y,swatch_width,row.h};
        const int cx = hit.x+hit.w/2, cy = hit.y+hit.h/2;
        if (i == color_ || SDL_PointInRect(&pointer_,&hit)) {
            c.circle(cx,cy,16,i == color_ ? light : grey);
            c.circle(cx,cy,14,panel);
        }
        c.circle(cx,cy,11,colors[i]);
    }
}
}
