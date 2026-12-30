#pragma once
#include "lab/desktop/feedback.hpp"
#include "lab/drive.hpp"
#include "lab/recording.hpp"
#include "lab/views.hpp"
#include <array>
#include <deque>
#include <filesystem>
#include <string_view>
#include <vector>

namespace sim::lab {
struct Course { const char* file; const char* name; };
constexpr Course courses[] = {
    {"switchyard","SWITCHYARD"}, {"chaser-depth-obstacles","DEPTH BLOCKS"},
    {"showcase","SHOWCASE"}, {"showcase-boxes","BOX CIRCUIT"}, {"room-run6","ROOM 06"},
    {"studio","STUDIO"}
};

constexpr const char* textures[] = {"map","plain","wood","carpet"};
constexpr int delays[] = {0,100,200,350,500};
constexpr int widths[] = {240,320,480,640};
constexpr int rates[] = {5,10,15,20,30};
constexpr int qualities[] = {50,65,80,90};
constexpr const char* angles[] = {"FRONT","FOLLOW","OVERHEAD","REAR"};
struct Options {
    int course = 0, texture = 0, seed = 7, raised = 0, lag = 0, width = 1, angle = 1;
    int motor = 0, light = 0, mode = 1, device = 0, rate = 4, quality = 2, record = 0;
    void adjust(int row, int delta);
    CameraBudget camera_budget() const;
    std::string value(int row) const;
    Json fidelity() const;
};

enum class Page { home, options, run };

class Application {
public:
    Application(SDL_Renderer* display, std::filesystem::path resources,
                std::filesystem::path saves, std::unique_ptr<Renderer> renderer);
    ~Application();
    bool save();
    void replay_file(const std::filesystem::path& path);
    void watch(World world);
    void set_remote_rtt(uint64_t us) { remote_rtt_us_ = us; }
    void handle(const SDL_Event& event);
    void update(double elapsed);
    void draw();
    bool feedback_active() const { return feedback_.active(); }
    bool running() const { return running_; }
    const Drive* drive() const { return drive_ ? &*drive_ : nullptr; }
    const World& world() const;
    bool current_image() const;
    bool idle() const { return queued_.empty() && !exporting_ && (!drive_ || drive_->paused()) && notice_seconds_ <= 0 && current_image(); }
    const auto& assets() const { return assets_; }
private:
    Canvas canvas_;
    Views views_;
    Feedback feedback_;
    std::filesystem::path resources_, saves_;
    std::shared_ptr<const AssetCatalog> assets_;
    Options options_;
    World preview_;
    std::optional<Drive> drive_;
    std::shared_ptr<const Tape> last_;
    std::unique_ptr<Recording> recording_, exporting_;
    struct PendingStep {
        Keys keys;
        View view;
        bool save = false, finish = false;
    };
    std::deque<PendingStep> queued_;
    bool resume_after_steps_ = false;
    std::optional<CameraFrame> delayed_;
    uint64_t next_exposure_us_ = 0;
    Texture image_{nullptr,SDL_DestroyTexture}, grid_{nullptr,SDL_DestroyTexture};
    std::optional<CameraFrame> frame_;
    std::shared_ptr<const Map> requested_map_;
    VehiclePose requested_pose_;
    double requested_steering_ = 0;
    bool requested_reverse_ = false;
    uint64_t requested_step_ = 0;
    View requested_view_ = View::preview;
    int requested_width_ = 0, requested_height_ = 0;
    Page page_ = Page::home;
    std::optional<uint64_t> remote_rtt_us_;
    bool running_ = true, truth_ = false, alternate_ = false;
    bool zoom_ = false, trace_ = false, equipment_ = false;
    bool awaiting_exposure_ = false;
    int selection_ = 0;
    int seed_digits_ = 0;
    struct Shortcut { Rect box; SDL_Scancode action; };
    std::vector<Shortcut> shortcuts_;
    View view_ = View::follow;
    std::array<bool,SDL_NUM_SCANCODES> keys_{};
    std::string notice_;
    double notice_seconds_ = 0, flash_ = 0;

    World spawn() const;
    void remember();
    void start(Mode mode, std::shared_ptr<const Tape> replay = {});
    void home();
    void activate(int delta = 1);
    void key(SDL_Scancode code);
    void click(SDL_Point point, bool pressed);
    Json navigation() const;
    Json feedback_context(const std::filesystem::path& dir) const;
    void clear_controls();
    void begin_recording();
    void flush_steps();
    void end_recording();
    void check_export(bool wait);
    void update_camera();
    bool visible_image() const;
    void notify(std::string message);
    Keys keys() const;
    View angle() const;
    void camera();
    void hint(int x, std::string_view key, std::string_view label, SDL_Scancode action = SDL_SCANCODE_UNKNOWN);
    void menu();
    void hud();
    const Metrics& metrics() const;
    void floor_plan(Rect bounds);
    void comparison_bar();
    void history();
};
}
