#pragma once
#include "core/json.hpp"
#include "lab/desktop/canvas.hpp"
#include <optional>
#include <vector>

namespace sim::lab {
enum class MarkupAction { none, changed, save, close };
enum class MarkupStatus { none, saved, failed };

// One frozen view, in Canvas logical pixels. Save commits the label being
// edited. Only paint() and document() belong in an export.
class Markup {
public:
    MarkupAction handle(const SDL_Event& event);
    void paint(Canvas& canvas);
    void tools(Canvas& canvas, MarkupStatus status = MarkupStatus::none);
    // Ordered items share type and rgb. Strokes carry width and [x,y] points.
    // Labels carry x,y (click anchor), size and text, fitted inside the view.
    Json document() const;

private:
    struct Item {
        Color color;
        std::vector<SDL_Point> points;
        std::string text; // empty for strokes, one anchor point for labels
    };
    struct Draft {
        SDL_Point anchor;
        std::string text;
        std::size_t cursor = 0;
    };
    std::vector<Item> items_;
    std::size_t visible_ = 0, points_ = 0; // the suffix is redo history
    std::optional<Draft> draft_;
    SDL_Point pointer_{-1,-1};
    int color_ = 0;
    bool text_ = false, drawing_ = false, focused_ = true;
    bool expanded_ = false, left_ = false, hidden_ = false;

    Rect place(Rect box) const;
    Rect selector() const;

    bool full() const;
    bool has_text() const;
    bool enabled(int control) const;
    void add(SDL_Point anchor, std::string text = {});
    void extend(SDL_Point point);
    void finish();
    MarkupAction key(const SDL_KeyboardEvent& event);
    MarkupAction select(int tool);
};
}
