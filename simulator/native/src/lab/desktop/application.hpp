#pragma once
#include "lab/desktop/editor.hpp"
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
constexpr int qualities[] = {50,65,75,80,90};
constexpr const char* angles[] = {"FRONT","FOLLOW","OVERHEAD","REAR"};
// Option values behind the rows of the Car + video panel, ending with Done.
constexpr int track_rows[] = {0,1,2,3,4,5,6,18,7};
constexpr int car_rows[] = {8,9,16,17,10,11,12,13,14,15};
struct Options {
    int course = 0, texture = 0, seed = 7, raised = 0, lag = 0, width = 1, angle = 1;
    int motor = 0, light = 0, mode = 1, device = 0, rate = 4, quality = 3, record = 0;
    int rendering = 0, lens = 0;
    int last_camera = int(Rendering::picar);
    bool object_motion = true;
    void adjust(int row, int delta);
    double jpeg_quality() const { return qualities[quality]/100.; }
    CameraBudget camera_budget() const;
    std::string value(int row) const;
    Json fidelity() const;
};

enum class Page { home, options, run, edit };

class Application {
public:
    Application(SDL_Renderer* display, std::filesystem::path resources,
                std::filesystem::path saves, std::unique_ptr<Renderer> renderer);
    ~Application();
    bool save();
    void replay_file(const std::filesystem::path& path, bool use_recorded = true);
    void watch(World world);
    void edit(const std::filesystem::path& map = {}); // without one, choose it first
    const Editor* editor() const { return editor_.get(); }
    void set_rendering(Rendering rendering) { options_.rendering = int(rendering); }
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
    std::string grid_epoch_;
    uint64_t grid_revision_ = 0;
    int grid_zoom_ = 0;
    std::optional<CameraFrame> frame_;
    std::shared_ptr<const Map> requested_map_;
    std::string requested_epoch_;
    uint64_t requested_revision_ = 0, interval_us_ = 0, latency_us_ = 0;
    VehiclePose requested_pose_;
    double requested_steering_ = 0;
    bool requested_reverse_ = false;
    uint64_t requested_step_ = 0;
    View requested_view_ = View::preview;
    int requested_width_ = 0, requested_height_ = 0;
    Rendering requested_rendering_ = Rendering::standard;
    double requested_quality_ = 0;
    Page page_ = Page::home;
    std::optional<uint64_t> remote_rtt_us_;
    bool running_ = true, truth_ = false, alternate_ = false;
    int zoom_ = 1;
    bool trace_ = false, equipment_ = false;
    bool replacing_ = false;
    bool use_recorded_ = true; // only applies to a lockstep replay
    bool details_ = false, driven_ = false;
    Vec touch_; // Last contact, forward and left of the car's center.
    Controls controls_;
    std::unique_ptr<Editor> editor_; // also while it waits for a drive to end
    static constexpr int home_count = 5;
    int options_count() const { return equipment_ ? int(std::size(car_rows)) : int(std::size(track_rows)); }
    int option_row(int i) const { return equipment_ ? car_rows[i] : track_rows[i]; }
    bool picar() const { return photographic(Rendering(options_.rendering)); }
    int selection_ = 0;
    int seed_digits_ = 0;
    View view_ = View::follow;
    std::array<bool,SDL_NUM_SCANCODES> keys_{};
    std::string notice_;
    double notice_seconds_ = 0;

    World spawn() const;
    void remember();
    void start(Mode mode, std::shared_ptr<const Tape> replay = {}, bool use_recorded = true);
    void home(); // or back to the editor
    void edit_event(const SDL_Event& event);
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
    const Tape::LockstepCapture* lockstep() const;
    bool tape_camera() const { return use_recorded_ && lockstep(); }
    bool exposure_step() const;
    CameraBudget display_camera() const;
    ImageSize target_size() const;
    bool changed_pose() const;
    bool switching() const;
    View shown_angle() const { return frame_ ? frame_->view : angle(); }
    bool visible_image() const { return frame_.has_value(); }
    void notify(std::string message, double seconds = 3.5);
    bool sprint_ready() const;
    Keys keys() const;
    View angle() const;
    // Actions that the current moment makes available, in either input method.
    struct Hint {
        std::string_view key, label;
        SDL_Scancode action = SDL_SCANCODE_UNKNOWN; // unknown for held keys
    };
    struct Prompt {
        std::string title, detail;
        Color tone{};
        std::vector<Hint> hints;
    };
    struct Contact { bool active = false, reverse = false, wedged = false; };
    void show_controls();
    void camera(Rect area);
    void menu();
    const char* front_source() const;
    void hud();
    const Metrics& metrics() const;
    double map_magnification() const;
    void floor_plan(Rect bounds);
    int readouts(const Contact& contact);
    void posture(int x, int y, const Contact& contact);
    void telemetry(int bottom);
    void history();
    Contact contact();
    void contact_edge(Rect view);
    Prompt prompt(const Contact& contact) const;
    void show_prompt(const Prompt& prompt, Rect view, int bottom);
    void tip(int y, std::string_view title, std::string_view detail, std::string_view key);
};
}
