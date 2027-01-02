#pragma once
#include "lab/case_checker.hpp"
#include "lab/desktop/feedback.hpp"
#include "lab/drive_pair.hpp"
#include "lab/drive_states.hpp"
#include "lab/floor_plan.hpp"
#include "lab/views.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace sim::lab {
// One camera picture of a comparison. Its name tells which drive and state it
// shows, so a late result can never pass for another one.
struct PictureName {
    std::size_t entry, policy, run, state;
    auto parts() const { return std::tie(entry,policy,run,state); }
    bool operator<(const PictureName& other) const { return parts() < other.parts(); }
    bool operator==(const PictureName& other) const { return parts() == other.parts(); }
    bool operator!=(const PictureName& other) const { return parts() != other.parts(); }
};

// The latest pictures, up to a fixed amount of memory.
class Pictures {
public:
    using Pixels = std::shared_ptr<const std::vector<unsigned char>>;
    static constexpr std::size_t max_bytes = 64*1024*1024;
    Pixels find(const PictureName& name); // null if it has to be made
    void add(const PictureName& name, std::vector<unsigned char> rgb);
private:
    struct Entry { Pixels rgb; std::uint64_t used; };
    std::map<PictureName,Entry> entries_;
    std::size_t bytes_ = 0;
    std::uint64_t uses_ = 0;
};

inline Color color(Tone tone) { return {Uint8(tone.r),Uint8(tone.g),Uint8(tone.b),255}; }

// A testbench for the directory of a policy comparison. One page lists the
// cases, the other one shows two drives of a case on a common clock. Nothing
// named in the directory is ever run, and only feedback reports are written.
class ComparisonView {
public:
    ComparisonView(SDL_Renderer* display, std::filesystem::path directory, std::filesystem::path saves,
                   std::shared_ptr<const AssetCatalog> assets, std::unique_ptr<Renderer> renderer);
    void handle(const SDL_Event& event);
    void update(std::uint64_t now_us = monotonic_us());
    void draw();
    bool running() const { return running_; }
    bool feedback_saved() const { return feedback_.saved(); }
    bool changed() const { return dirty_; }
    bool busy() const;      // whether another update can bring something new
    bool settled() const;   // everything on this page is ready and current
    Json describe() const;  // what it shows, as in a feedback report

private:
    // Pointer targets that no key stands for. They lie above SDL's own codes.
    static constexpr int pick_row = SDL_NUM_SCANCODES, pick_filter = pick_row+64, pick_pair = pick_filter+16;
    static constexpr int visible_rows = 15;
    static constexpr std::array<double,5> speeds{.25,.5,1,2,4};
    static constexpr Rect plan_box{16,632,240,160};

    enum class Page { cases, drives };
    enum class Filter { all, contact, commands, same, excluded };
    struct Side {
        std::size_t policy = 0;
        std::optional<std::size_t> run{}; // none without usable evidence
    };
    struct Pane {
        Texture texture{nullptr,SDL_DestroyTexture};
        ImageSize size{};
        std::optional<PictureName> shown{}; // what the texture holds
        Pictures::Pixels pixels{};
        std::optional<DriveStates> states{};
        std::optional<World> here{};        // the car at the position
    };
    using Line = std::vector<SDL_FPoint>;
    // A value over the clock: a line, or the range within each pixel column if
    // there are more steps than pixels.
    struct Trace {
        Line line{};
        std::vector<Rect> columns{};
        bool empty() const { return line.empty() && columns.empty(); }
    };
    // What a page needs for two drives of any length, made once when they open.
    struct Way {
        Line points{};                     // on the plan, a pixel apart
        std::vector<std::size_t> states{}; // where the drive reached them
        std::vector<Rect> contacts{};      // on the clock
        Trace steering{}, duty{}, response{};
    };
    struct Event { std::string title, detail; Color shade{}; };
    struct Column { std::string factor; int x, width; }; // no factor for the map

    Canvas canvas_;
    Controls controls_;
    Feedback feedback_;
    std::filesystem::path saves_;
    std::shared_ptr<const AssetCatalog> assets_;
    PolicyRuns runs_;
    CaseChecker checker_;
    Views views_;
    Pictures pictures_;
    bool running_ = true, dirty_ = true;

    // The list of cases
    Page page_ = Page::cases;
    std::vector<bool> checked_;
    std::size_t left_to_check_;
    std::vector<std::pair<std::size_t,std::size_t>> pairs_{}; // of policies
    std::size_t pair_ = 0;
    // Indexed once per checked case, even for long, identical repeats.
    std::vector<std::vector<std::optional<std::size_t>>> other_runs_;
    std::vector<PairResult> results_;       // for this pair, where checked
    std::vector<std::size_t> rows_{};       // cases that pass the filter, in order
    std::size_t selected_ = 0, first_row_ = 0;
    Filter filter_ = Filter::all;
    bool by_difference_ = true, touched_ = false;
    std::string headline_;
    std::vector<Column> columns_{};
    Texture plan_{nullptr,SDL_DestroyTexture}; // of this page and selection

    // Two drives of the selected case
    std::array<Side,2> sides_{};
    std::array<Pane,2> panes_{};
    DrivePair drives_;
    std::optional<std::size_t> repeats_of_{}; // a policy against itself
    std::size_t position_ = 0;
    bool live_ = false, details_ = false, dragging_ = false;
    PlanView plan_view_{};
    std::array<Way,2> ways_{};
    Line apart_{};
    bool charted_ = false;

    // Pictures on their way. Only one is made at a time.
    std::optional<PictureName> making_{};
    std::string making_epoch_;
    std::vector<std::optional<bool>> start_matches_; // the record, by case

    // Playback follows the clock but waits for the pictures of its next stop.
    bool playing_ = false;
    int speed_ = 2;
    std::size_t play_from_ = 0;
    std::uint64_t play_since_ = 0;
    std::optional<std::size_t> stop_{};

    const PolicyCase& entry() const { return runs_.cases[selected_]; }
    const PolicyRun* run(int side) const;
    const World* car(int side) const; // at the position, once the replay got there
    std::string side_name(int side) const;
    // Of the two drives at the position, unless a picture or a command is missing.
    std::optional<bool> same_images() const;
    std::optional<bool> same_commands() const;
    Color tone(int side) const;
    double fps() const;

    void take_cases();
    void arrange();
    bool passes(std::size_t index) const;
    void select(std::size_t index);
    void move_selection(int by);
    void change_pair(std::size_t pair);
    void open();
    void seek(std::size_t position);
    void step_image(int by);
    std::vector<std::size_t> unrepeated() const;
    void compare_repeats();
    void play(std::uint64_t now);
    void restart_clock(std::uint64_t now);

    std::optional<PictureName> wanted(int side, std::size_t position) const;
    bool ready(std::size_t position);
    void update_states();
    void update_pictures();
    void key(SDL_Scancode code, std::uint64_t now);
    void click(SDL_Point point, int clicks, std::uint64_t now);
    void scrub(int x);

    std::vector<Column> condition_columns();
    void draw_cases();
    void draw_summary(Rect box);
    void draw_plan_picture(Rect box, bool results);
    void draw_drives();
    void draw_pane(int side, Rect box);
    void draw_details(int side, Rect box);
    void draw_plan(Rect box);
    void draw_chart(Rect box);
    void draw_transport(int y);
    void make_chart();
    template<class Value> Trace trace(std::size_t steps, int middle, int reach, Value&& value) const;
    void draw_trace(const Trace& trace, int width, Color color);
    void show_controls();
    int chart_x(std::size_t state) const;
    SDL_FPoint on_plan(Vec p) const;
    Event event() const;
    Json navigation() const;
    Json feedback_context(const std::filesystem::path& dir) const;
};
}
