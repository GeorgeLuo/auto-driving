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
void check(int code) {
    if (code < 0) throw std::runtime_error(SDL_GetError());
}
}

Canvas::Canvas(SDL_Renderer* renderer) : renderer_(renderer) {
    check(SDL_RenderSetLogicalSize(renderer,width,height));
    check(SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND));
    rescale();
}

Texture Canvas::texture(int w, int h, Uint32 format) {
    Texture result(SDL_CreateTexture(renderer_,format,SDL_TEXTUREACCESS_STREAMING,w,h),SDL_DestroyTexture);
    if (!result) throw std::runtime_error(SDL_GetError());
    return result;
}

// Lettering keeps its logical layout at every window size. Only its masks
// follow the output, so a high-density display does not enlarge small ones.
void Canvas::rescale() {
    float x = 1, y = 1;
    SDL_RenderGetScale(renderer_,&x,&y);
    if (x == scale_ || !(x > 0)) return;
    scale_ = x;
    letters_.clear();
    discs_.clear();
}

Canvas::Mask Canvas::mask(int w, int h, const std::vector<Color>& pixels) {
    Mask result{texture(w,h),w,h};
    check(SDL_UpdateTexture(result.texture.get(),nullptr,pixels.data(),w*sizeof(Color)));
    check(SDL_SetTextureBlendMode(result.texture.get(),SDL_BLENDMODE_BLEND));
    return result;
}

// Place a mask on whole output pixels. A software target truncates, so the
// small offset keeps an exact edge from falling one pixel short.
void Canvas::stamp(const Mask& mask, float x, float y, Color color) {
    auto snap = [&](float v) { return (std::round(v*scale_)+.01f)/scale_; };
    SDL_FRect box{snap(x),snap(y),(mask.width+.01f)/scale_,(mask.height+.01f)/scale_};
    SDL_SetTextureColorMod(mask.texture.get(),color.r,color.g,color.b);
    SDL_SetTextureAlphaMod(mask.texture.get(),color.a);
    check(SDL_RenderCopyF(renderer_,mask.texture.get(),nullptr,&box));
}

const Canvas::Letter& Canvas::letter(char c, int size) {
    auto [it,create] = letters_.try_emplace({c,size});
    auto& letter = it->second;
    if (create) {
        const auto drawn = draw_letter(c,size,scale_);
        std::vector<Color> pixels;
        pixels.reserve(drawn.coverage.size());
        for (auto alpha : drawn.coverage) pixels.push_back({255,255,255,alpha});
        letter.advance = drawn.advance;
        letter.mask = mask(drawn.width,drawn.height,pixels);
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
        if (c != ' ') stamp(g.mask,float(x-2),float(y-2),color);
        x += g.advance + spacing;
    }
}
void Canvas::icon(Rect rect, Icon icon, int size, Color color) {
    const char c = char(icon);
    const int ink = letter(c,size).advance-int(std::round(.14f*size));
    text(rect.x+(rect.w-ink)/2,rect.y+(rect.h-size-2)/2,{&c,1},size,color);
}
int Canvas::keycap(int x, int y, std::string_view key, Color color) {
    const int w = std::max(24,measure(key,12)+12);
    fill({x,y,w,24},palette::raised);
    outline({x,y,w,24},palette::grey);
    center({x+1,y,w,24},key,12,color);
    return w;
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
std::vector<std::string> Canvas::wrap(const std::string& text, int size, int width) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line;std::getline(in,line);) {
        std::size_t start = 0;
        while (start < line.size()) {
            std::size_t end = start, word = start;
            int w = 0;
            while (end < line.size() && (w += letter(line[end],size).advance) <= width) {
                if (line[end] == ' ') word = end+1;
                ++end;
            }
            if (end < line.size() && word > start) end = word;
            else if (end == start) ++end; // wider than the line on its own
            lines.push_back(line.substr(start,end-start));
            start = end;
        }
    }
    return lines;
}
void Canvas::right(int x, int y, std::string_view str, int size, Color color, int spacing) {
    text(x-measure(str,size,spacing),y,str,size,color,spacing);
}
void Canvas::image(SDL_Texture* texture, Rect rect) {
    check(SDL_RenderCopy(renderer_,texture,nullptr,&rect));
}
void Canvas::clear(Color color) {
    rescale();
    SDL_SetRenderDrawColor(renderer_,color.r,color.g,color.b,color.a);
    check(SDL_RenderClear(renderer_));
}
void Canvas::fill(Rect rect, Color color) {
    SDL_SetRenderDrawColor(renderer_,color.r,color.g,color.b,color.a);
    check(SDL_RenderFillRect(renderer_,&rect));
}
void Canvas::fill(const std::vector<Rect>& rects, Color color) {
    if (rects.empty()) return;
    SDL_SetRenderDrawColor(renderer_,color.r,color.g,color.b,color.a);
    check(SDL_RenderFillRects(renderer_,rects.data(),int(rects.size())));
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
// Feather one output pixel across each edge. Plain lines alias on a dense
// display and can vanish when the window scales the canvas down.
void Canvas::stroke(const std::vector<SDL_FPoint>& path, float width, Color color) {
    vertices_.clear();
    const float half = std::max(width,1/scale_)/2, soft = .5f/scale_;
    Color clear = color;
    clear.a = 0;
    for (std::size_t i=1;i<path.size();++i) {
        const auto a = path[i-1], b = path[i];
        const float dx = b.x-a.x, dy = b.y-a.y, length = std::hypot(dx,dy);
        if (length < .001f) continue;
        const float u = -dy/length, v = dx/length;
        const std::pair<float,Color> rail[] = {{-half-soft,clear},{soft-half,color},{half-soft,color},{half+soft,clear}};
        for (int j=0;j<3;++j) {
            auto corner = [&](SDL_FPoint p, int k) {
                return SDL_Vertex{{p.x+rail[k].first*u,p.y+rail[k].first*v},rail[k].second,{}};
            };
            for (auto vertex : {corner(a,j),corner(b,j),corner(b,j+1),corner(a,j),corner(b,j+1),corner(a,j+1)})
                vertices_.push_back(vertex);
        }
    }
    if (!vertices_.empty())
        check(SDL_RenderGeometry(renderer_,nullptr,vertices_.data(),int(vertices_.size()),nullptr,0));
}
void Canvas::circle(int x, int y, int radius, Color color) {
    if (radius <= 32) {
        auto [it,create] = discs_.try_emplace(radius);
        if (create) {
            const int n = int(std::ceil((2*radius+3)*scale_));
            const float r = (radius+.5f)*scale_, middle = (radius+1.5f)*scale_;
            std::vector<Color> pixels(n*n,{255,255,255,0});
            for (int j=0;j<n;++j)
                for (int i=0;i<n;++i)
                    pixels[j*n+i].a = static_cast<Uint8>(255*std::clamp(r+.5f-std::hypot(i+.5f-middle,j+.5f-middle),0.f,1.f));
            it->second = mask(n,n,pixels);
        }
        stamp(it->second,float(x-radius-1),float(y-radius-1),color);
        return;
    }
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

void Controls::button(Canvas& c, Rect box, Canvas::Icon icon, SDL_Scancode action, bool selected) {
    c.button(box,"",hovered(box),selected);
    c.icon(box,icon,14,palette::light);
    bind(box,action);
}

void Controls::launcher(Canvas& c) {
    button(c,{1056,20,144,40},"Controls",SDL_SCANCODE_F1,open);
}

void Controls::menu(Canvas& c, const std::vector<Item>& items) {
    using namespace palette;
    clear();
    constexpr int stride = 38;
    const Rect popup{880,70,376,int(items.size())*stride+12};
    c.fill(popup,panel);
    c.outline(popup,edge);
    int y = popup.y+6;
    for (const auto& item : items) {
        Rect row{popup.x+6,y,popup.w-12,stride};
        bool enabled = item.action != SDL_SCANCODE_UNKNOWN;
        if (enabled) {
            if (hovered(row)) c.fill(row,raised);
            bind(row,item.action);
        }
        const int top = y+(stride-15)/2;
        c.text(row.x+12,top,item.title,13,enabled ? light : grey);
        c.text(row.x+24+c.measure(item.title,13),top+1,item.state,12,grey);
        c.right(row.x+row.w-12,top,item.key,13,grey);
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
    for (auto i=targets_.size();i--;) {
        const auto target = targets_[i];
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
