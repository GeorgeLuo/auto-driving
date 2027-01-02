#pragma once
#include "lab/check.hpp"
#include "lab/desktop/canvas.hpp"
#include "lab/pictures.hpp"
#include "lab/scene_edit.hpp"
#include "lab/scene_file.hpp"
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sim::lab {
// The page for editing a map, the start and the car on a plan from above. All
// it changes is the scenario file that the command line tools read as well.
// What it says about the start comes from the same check as native-sim-check.
class Editor {
public:
    Editor(Canvas& canvas, Controls& controls, std::shared_ptr<const AssetCatalog> assets,
           const std::filesystem::path& resources, const std::filesystem::path& saves, ImageRequest camera);

    void choose();                                // pick a map to start from
    void open(const std::filesystem::path& path); // a new file begins as an empty room

    // What the application has to do next.
    enum class Wish { none, drive, feedback, leave, quit };
    Wish wish() { return std::exchange(wish_,Wish::none); }
    bool may_quit(); // false while changes are not saved. Then it asks first

    void handle(const SDL_Event& event);
    void update();
    void draw();
    bool settled() const;              // every picture and check is up to date
    std::optional<World> start() const; // none if the car does not fit
    const SceneEdit* scene() const { return edit_ ? &*edit_ : nullptr; }
    Rendering rendering() const { return camera_.rendering; } // of the front camera
    Json describe() const;             // for a feedback report

private:
    static constexpr Rect plan_area{24,76,840,640};
    static constexpr ImageSize plan_size{plan_area.w,plan_area.h};
    static constexpr int picker_columns = 7, picker_rows = 4;

    // Pointer targets that no key stands for. They lie above SDL's own codes.
    enum Action {
        row_value = SDL_NUM_SCANCODES, row_less = row_value+32, row_more = row_less+32, panel_tab = row_more+32, tile = panel_tab+8,
        add_object = tile+48, add_box, undo, redo, save, drive, duplicate, erase, whole_room, next_object, other_rendering,
        answer_save, answer_discard, answer_stay, leave
    };
    using Panel = SceneEdit::Panel;
    using Setting = SceneEdit::Setting;

    // A value while it is typed. Refused text stays for correction.
    struct Entry {
        Setting setting;
        std::string text;
        bool fresh = true; // typing replaces the whole value
        std::string refusal{};
    };
    struct Picker {
        enum class For { map, object, setting } purpose;
        std::string title;
        struct Choice { std::string name, caption; };
        std::vector<Choice> choices{};
        std::vector<std::size_t> shown{}; // those that match the search
        std::string search{}, pictures{}; // the kind of its pictures
        std::size_t selected = 0, first = 0;
        std::optional<Setting> setting{};
    };
    struct Drag {
        enum class Kind { pan, object, car, turn_object, turn_car, size } kind;
        SDL_Point from;
        Vec grab{};      // from the middle of the object to the pointer
        bool begun = false;
        int corner = 0;
    };
    struct Checking { std::uint64_t number; Json scene; ImageRequest image; };
    struct Checked { std::uint64_t number; CheckedCase result; };
    struct Plan { std::shared_ptr<const Map> map; PlanView view; ImageSize size; };
    struct PlanShown { Plan plan; DecodedImage picture; };
    struct Outline { std::vector<Vec> points; bool blocks; };

    Canvas& canvas_;
    Controls& controls_;
    std::shared_ptr<const AssetCatalog> assets_;
    std::filesystem::path originals_, maps_;
    SceneFile file_;
    std::optional<SceneEdit> edit_;
    Wish wish_ = Wish::none;

    Panel panel_ = Panel::room;
    std::optional<std::size_t> object_, hovered_;
    bool car_ = false; // the car is selected on the plan
    std::size_t row_ = 0, first_row_ = 0;
    std::optional<Entry> entry_;
    std::optional<Picker> picker_;
    std::optional<Drag> drag_;
    bool asking_ = false, quitting_ = false;
    std::string notice_;
    bool trouble_ = false; // the notice is about something that did not work

    PlanView view_{{},1};
    bool whole_ = true;    // the view follows the size of the room
    std::uint64_t number_ = 0; // of the current scenario
    std::shared_ptr<const Map> outlined_;
    std::vector<Outline> outlines_;
    std::shared_ptr<const Map> requested_map_;
    PlanView requested_view_{{},0}, shown_view_{{},0};
    bool requested_sharp_ = false; // pictures are smaller and faster during a drag
    ImageRequest camera_;
    Rendering last_camera_ = Rendering::picar;
    std::uint64_t requested_check_ = 0;
    std::optional<Checked> checked_;
    Texture plan_{nullptr,SDL_DestroyTexture}, front_{nullptr,SDL_DestroyTexture};
    std::map<std::string,Texture> thumbnails_;

    // The threads come last, so that they end first.
    Newest<Plan,PlanShown> planner_;
    Newest<Checking,Checked> checker_;
    std::unique_ptr<PictureList> pictures_;

    void begin();
    void changed();
    void tell(const std::string& text, bool trouble = false);
    template<class Work> bool attempt(Work&& work); // tells what went wrong
    std::vector<Setting> rows() const;
    void show_panel(Panel panel);
    void select(std::optional<std::size_t> object);
    void select_car();
    void perform(int action, bool repeat = false);
    void step(int direction, bool repeat);
    void begin_entry(const std::string& first = {});
    void end_entry();
    bool commit();
    void type(const std::string& text);
    void pick_setting(const Setting& setting);
    Picker object_picker() const;
    void show_picker(Picker picker);
    void close_picker();
    void search();
    void move_choice(std::ptrdiff_t by);
    void chosen(std::string name); // a copy, since it closes the list
    void key(const SDL_KeyboardEvent& event);
    void press(SDL_Point point, Uint8 clicks);
    void move(SDL_Point point, bool held);
    void wheel(int by);
    bool write();
    void ask_or(Wish wish);

    double scale() const;
    SDL_FPoint on_plan(Vec p) const;
    Vec on_floor(SDL_Point point) const;
    std::optional<SDL_FPoint> turn_handle() const;
    std::vector<SDL_FPoint> size_handles() const;
    void refresh_outlines();
    void upload(Texture& texture, const DecodedImage& picture);

    void draw_header();
    void draw_plan();
    void draw_selection();
    void draw_car();
    void draw_body(const VehiclePose& pose, Color tone);
    void draw_front();
    void draw_panel();
    void draw_row(const Setting& setting, std::size_t index, Rect box);
    void draw_status();
    void draw_picker();
    void draw_question();
    void draw_controls();
};
}
