#pragma once
#include "lab/desktop/markup.hpp"
#include "server/world.hpp"
#include <bitset>
#include <deque>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>

namespace sim::lab {
// The shared desktop destination. Create it only to write a run, map or report.
std::filesystem::path runs_path(const std::filesystem::path& root);
std::filesystem::path runs_directory(const std::filesystem::path& root);

// Presentation-only. No raw key log, input injection, recorder or server link.
// UI events and vehicle samples have independent retention so a long drive
// cannot evict the navigation that configured it.
class Feedback {
public:
    static constexpr std::size_t max_events = 512, max_samples = 600;
    static constexpr std::size_t max_bytes = 8*1024*1024;
    explicit Feedback(SDL_Renderer* renderer);
    Feedback(SDL_Renderer* renderer, std::ostream& messages);
    ~Feedback();
    void new_run() { ++run_; }
    void event(uint64_t frame, const char* action, Json details = nullptr);
    void tick(const World& a, const World* b, bool observer = false);

    bool open(uint64_t frame, const char* source);
    bool active() const { return bool(markup_); }
    bool saving() const { return save_; }
    bool saved() const { return status_ == MarkupStatus::saved; }
    bool handle(const SDL_Event& event, uint64_t frame);
    void button(Canvas& canvas);
    using WriteContext = std::function<Json(const std::filesystem::path&)>;
    void draw(Canvas& canvas, uint64_t frame, const std::filesystem::path& saves, const WriteContext& write_context);

private:
    struct Stamp { uint64_t id, us, run, frame; };
    struct Interaction { Stamp stamp; const char* action; Json details; };
    struct Sample {
        Stamp stamp;
        double seconds;
        std::optional<Input> requested;
        Input applied;
        std::optional<Input> applied_b;
    };
    Stamp stamp(uint64_t frame);
    Json timeline() const;
    void close();
    SDL_Renderer* renderer_;
    std::ostream& messages_;
    std::unique_ptr<Markup> markup_;
    MarkupStatus status_ = MarkupStatus::none;
    bool save_ = false, hovering_ = false, focused_ = true;
    std::bitset<SDL_NUM_SCANCODES> pressed_;
    const uint64_t origin_ = monotonic_us();
    uint64_t id_ = 0, run_ = 0, opened_us_ = 0, lost_events_ = 0, lost_ticks_ = 0;
    std::deque<Interaction> events_;
    std::deque<Sample> ticks_;
};

// Recreate and check the recorded cut without SDL video. Passing a display
// also opens a local, read-only view of the two images and interaction log.
Json review_feedback(const std::filesystem::path& directory,
                     std::shared_ptr<const AssetCatalog> assets, SDL_Renderer* display = nullptr);
}
