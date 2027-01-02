#include "lab/desktop/feedback.hpp"
#include "lab/desktop/feedback_image.hpp"
#include "lab/files.hpp"
#include "lab/tape.hpp"
#include <iostream>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
constexpr Rect toggle{1208,20,48,40};
}

Feedback::Feedback(SDL_Renderer* renderer) : Feedback(renderer,std::cout) {}
Feedback::Feedback(SDL_Renderer* renderer, std::ostream& messages) : renderer_(renderer), messages_(messages) {}

Feedback::~Feedback() { close(); }

fs::path runs_path(const fs::path& root) {
    if (!root.empty()) return root;
    std::unique_ptr<char,decltype(&SDL_free)> pref(SDL_GetPrefPath("Automa","Chase Lab"),SDL_free);
    if (!pref) throw std::runtime_error(SDL_GetError());
    return fs::path(pref.get())/"runs";
}

fs::path runs_directory(const fs::path& root) {
    auto path = runs_path(root);
    fs::create_directories(path);
    return path;
}

Feedback::Stamp Feedback::stamp(uint64_t frame) {
    return {++id_,monotonic_us()-origin_,run_,frame};
}

void Feedback::event(uint64_t frame, const char* action, Json details) {
    events_.push_back({stamp(frame),action,std::move(details)});
    if (events_.size() > max_events) {
        events_.pop_front();
        ++lost_events_;
    }
}

void Feedback::tick(const World& a, const World* b, bool observer) {
    // No JSON work per simulation step. An observer has only sampled
    // applied motion. A local A/B comparison shares one requested command.
    ticks_.push_back({stamp(a.frame),a.simulation_time,observer ? std::nullopt : std::optional(a.input),
                      a.applied_input(),b ? std::optional(b->applied_input()) : std::nullopt});
    if (ticks_.size() > max_samples) {
        ticks_.pop_front();
        ++lost_ticks_;
    }
}

Json Feedback::timeline() const {
    Json rows = Json::array();
    auto i = events_.begin();
    auto t = ticks_.begin();
    while (i != events_.end() || t != ticks_.end()) {
        bool ui = t == ticks_.end() || (i != events_.end() && i->stamp.id < t->stamp.id);
        auto s = ui ? i->stamp : t->stamp;
        Json row = {{"id",s.id},{"sessionUs",s.us},{"run",s.run},{"frame",s.frame}};
        if (ui) {
            row.update({{"action",i->action},{"details",i->details}});
            ++i;
        } else {
            row.update({{"action",t->requested ? "tick" : "observer-sample"},
                        {"timeSeconds",t->seconds},
                        {"requested",t->requested ? recorded_input(*t->requested) : Json(nullptr)},
                        {"applied",recorded_input(t->applied)},
                        {"appliedB",t->applied_b ? recorded_input(*t->applied_b) : Json(nullptr)}});
            ++t;
        }
        rows.push_back(std::move(row));
    }
    return {{"omittedInteractions",lost_events_},{"omittedSamples",lost_ticks_},{"entries",std::move(rows)}};
}

void Feedback::button(Canvas& c) {
    // Both presentations draw this before the clean image is captured.
    // The active selector belongs to the editor's final overlay pass only.
    if (active()) return;
    using namespace palette;
    c.button(toggle,"",hovering_);
    const int x = toggle.x+toggle.w/2, y = toggle.y+toggle.h/2;
    c.triangle({x-9,y+9},{x-8,y+3},{x-3,y+8},light);
    c.triangle({x-7,y+2},{x+3,y-8},{x+8,y-3},light);
    c.triangle({x+8,y-3},{x-2,y+7},{x-7,y+2},light);
    if (hovering_) {
        const int w = c.measure("Feedback   F2",13)+24;
        c.fill({toggle.x-8-w,toggle.y,w,toggle.h},panel);
        c.text(toggle.x+4-w,y-8,"Feedback",13,light);
        c.right(toggle.x-20,y-8,"F2",13,grey);
    }
}

bool Feedback::open(uint64_t frame, const char* source) {
    if (!focused_ || active()) return false;
    markup_ = std::make_unique<Markup>();
    pressed_.reset();
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_StartTextInput();
    event(frame,"feedback-open",{{"source",source}});
    opened_us_ = events_.back().stamp.us;
    return true;
}

void Feedback::close() {
    if (active()) SDL_StopTextInput();
    markup_.reset();
    save_ = false;
    status_ = MarkupStatus::none;
}

bool Feedback::handle(const SDL_Event& e, uint64_t frame) {
    if (e.type == SDL_QUIT || (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE))
        return false;
    if (e.type == SDL_WINDOWEVENT) {
        if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            event(frame,"resize",{{"windowWidth",e.window.data1},{"windowHeight",e.window.data2}});
        if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            focused_ = hovering_ = false;
            pressed_.reset();
        }
        if (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) focused_ = true;
        if (e.window.event == SDL_WINDOWEVENT_LEAVE || e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            hovering_ = false;
    }
    if (e.type == SDL_DROPTEXT || (active() && e.type == SDL_DROPFILE)) {
        SDL_free(e.drop.file);
        return true;
    }

    const bool key = e.type == SDL_KEYDOWN;
    const bool chord = key && (e.key.keysym.mod & (KMOD_CTRL | KMOD_GUI));
    const bool shortcut = key && (e.key.keysym.scancode == SDL_SCANCODE_F2 ||
        (chord && (e.key.keysym.mod & KMOD_SHIFT) && e.key.keysym.scancode == SDL_SCANCODE_F));
    const bool click = e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT;
    if (!active()) {
        if (e.type == SDL_MOUSEMOTION && !e.motion.state) {
            SDL_Point p{e.motion.x,e.motion.y};
            const bool over = focused_ && SDL_PointInRect(&p,&toggle);
            const bool changed = over != hovering_;
            hovering_ = over;
            return changed; // also repaint a paused inspector on entry and exit
        }
        if (key || click) hovering_ = false;
        // Accept repeats only after a fresh press outside the editor.
        if (key || e.type == SDL_KEYUP) {
            auto code = e.key.keysym.scancode;
            if (code >= SDL_NUM_SCANCODES) return true;
            if (key && e.key.repeat && (shortcut || !pressed_[code])) return true;
            pressed_[code] = key;
        }
        SDL_Point point = click ? SDL_Point{e.button.x,e.button.y} : SDL_Point{};
        if (!shortcut && !SDL_PointInRect(&point,&toggle)) return false;
        open(frame,click ? "click" : "shortcut");
        return true;
    }

    if (shortcut && (!focused_ || e.key.repeat)) return true;
    auto action = shortcut ? MarkupAction::close : markup_->handle(e);
    switch (action) {
    case MarkupAction::close:
        event(frame,"feedback-close");
        close();
        break;
    case MarkupAction::save: save_ = true; break;
    case MarkupAction::changed:
        status_ = MarkupStatus::none;
        // Never retain drafts, text events, or a sequence of typed keys.
        if (chord && (e.key.keysym.scancode == SDL_SCANCODE_Z || e.key.keysym.scancode == SDL_SCANCODE_Y))
            event(frame,e.key.keysym.scancode == SDL_SCANCODE_Z && !(e.key.keysym.mod & KMOD_SHIFT)
                        ? "feedback-undo" : "feedback-redo");
        else if (click) event(frame,"feedback-click",{{"x",e.button.x},{"y",e.button.y}});
        break;
    case MarkupAction::none: break;
    }
    return true;
}

void Feedback::draw(Canvas& c, uint64_t frame, const fs::path& saves, const WriteContext& write_context) {
    if (!save_) {
        markup_->paint(c);
    } else {
        save_ = false;
        bool painted = false;
        try {
            // Read the same back buffer on both sides of the ink pass, before
            // editor controls or present. No camera re-render or next tick.
            event(frame,"feedback-export");
            const auto clean = feedback_pixels(renderer_);
            markup_->paint(c);
            painted = true;
            const auto marked = feedback_pixels(renderer_);
            if (clean.size.width != marked.size.width || clean.size.height != marked.size.height)
                throw std::runtime_error("Drawable resized during export");
            auto path = runs_directory(saves)/("feedback-"+new_epoch());
            RecordingOutput out(path);
            auto report = write_context(out.directory());
            report.update({{"kind","feedback"},{"version",1},{"classification","non-sensor"},
                {"capture",{{"sessionUs",events_.back().stamp.us},{"openedUs",opened_us_},{"run",run_},{"frame",frame},
                            {"width",clean.size.width},{"height",clean.size.height},
                            {"logicalWidth",Canvas::width},{"logicalHeight",Canvas::height},
                            {"viewRgbFnv32",recording_checksum(clean.rgb)},
                            {"annotatedRgbFnv32",recording_checksum(marked.rgb)}}},
                {"annotations",markup_->document()},{"timeline",timeline()}});
            report["reportFnv32"] = recording_checksum(report.dump());
            auto bytes = report.dump()+"\n";
            if (bytes.size() > max_bytes) throw std::length_error("Feedback exceeds 8 MiB");
            write_feedback_png(out.directory()/"view.png",clean);
            write_feedback_png(out.directory()/"annotated.png",marked);
            write_recording_file(out.directory()/"report.json",bytes);
            out.finish();
            messages_ << "Saved feedback " << path << std::endl;
            status_ = MarkupStatus::saved;
        } catch (const std::exception& error) {
            if (!painted) markup_->paint(c);
            std::cerr << "Feedback export failed: " << error.what() << '\n';
            status_ = MarkupStatus::failed;
            event(frame,"feedback-export-failed");
        }
    }
    markup_->tools(c,status_);
}
}
