#include "lab/desktop/editor.hpp"
#include "lab/images.hpp"
#include "lab/lockstep.hpp"
#include "lab/scene.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
constexpr double grid = .05; // U, for everything that is dragged
constexpr const char* empty_choice = "Empty room";

double snapped(double value, bool fine) { return fine ? value : std::round(value/grid)*grid; }

bool printable(const std::string& text) {
    return std::all_of(text.begin(),text.end(),[](char c) { return c >= ' ' && c <= '~'; });
}

std::string lower(std::string text) {
    for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return text;
}

// The worker has a renderer of its own, so that no picture waits for another.
std::shared_ptr<const Renderer> own_renderer(unsigned workers) { return make_renderer("software",workers); }
}

Editor::Editor(Canvas& canvas, Controls& controls, std::shared_ptr<const AssetCatalog> assets,
               const fs::path& resources, const fs::path& saves, ImageRequest camera)
    : canvas_(canvas), controls_(controls), assets_(std::move(assets)), originals_(resources/"maps"), maps_(saves/"maps"),
      file_(maps_,originals_), camera_(camera),
      planner_([renderer=own_renderer(2)](const Plan& plan, const std::atomic_bool& obsolete) -> std::optional<PlanShown> {
          auto picture = plan_picture(*renderer,*plan.map,plan.view,plan.size,obsolete);
          if (!picture) return std::nullopt;
          return PlanShown{plan,std::move(*picture)};
      }),
      checker_([renderer=own_renderer(1),assets=assets_](const Checking& request, const std::atomic_bool&) {
          return std::optional(Checked{request.number,check_case(request.scene,Json::object(),request.image,assets,renderer)});
      }) {}

// Opening

void Editor::choose() {
    Picker picker{Picker::For::map,"Choose a map to start from"};
    picker.pictures = "map";
    picker.choices.push_back({empty_choice,"New map"});
    for (const auto& path : SceneFile(maps_,originals_).saved()) picker.choices.push_back({path.string(),"Saved"});
    std::vector<std::string> bundled;
    for (const auto& path : SceneFile(originals_,{}).saved()) bundled.push_back(path.string());
    for (const auto& path : bundled) picker.choices.push_back({path,"Opens as a copy"});
    for (auto entry=thumbnails_.begin();entry!=thumbnails_.end();) // files can have changed
        entry = entry->first.rfind("map/",0) == 0 ? thumbnails_.erase(entry) : std::next(entry);
    show_picker(std::move(picker));
}

void Editor::open(const fs::path& path) {
    SceneFile file(maps_,originals_);
    Json document;
    if (fs::exists(fs::symlink_status(path))) document = file.open(path);
    else {
        file = SceneFile(path.parent_path(),originals_);
        document = empty_room(path.stem().string());
        file.begin(path.stem().string());
    }
    SceneEdit edit(std::move(document),assets_); // throws if it does not load
    file_ = std::move(file);
    edit_.emplace(std::move(edit));
    begin();
}

void Editor::begin() {
    if (picker_) close_picker();
    end_entry();
    drag_.reset();
    asking_ = quitting_ = false;
    wish_ = Wish::none;
    panel_ = Panel::room;
    object_.reset();
    hovered_.reset();
    car_ = false;
    row_ = first_row_ = 0;
    whole_ = true;
    notice_.clear();
    plan_.reset();
    front_.reset();
    checked_.reset();
    requested_map_.reset();
    changed();
}

void Editor::changed() {
    ++number_;
    if (object_ && *object_ >= edit_->objects().size()) object_.reset();
    hovered_.reset();
    if (whole_) view_ = room_view(*edit_->configuration().map,plan_size);
    const auto count = rows().size();
    row_ = count ? std::min(row_,count-1) : 0;
}

bool Editor::may_quit() {
    if (!edit_ || !edit_->modified() || quitting_) return true;
    ask_or(Wish::quit);
    return false;
}

void Editor::ask_or(Wish wish) {
    end_entry();
    if (edit_ && edit_->modified()) {
        asking_ = true;
        quitting_ = wish == Wish::quit;
    } else wish_ = wish;
}

void Editor::tell(const std::string& text, bool trouble) {
    notice_ = text;
    trouble_ = trouble;
}

template<class Work>
bool Editor::attempt(Work&& work) {
    try {
        const auto before = edit_->document();
        const bool done = work();
        if (edit_->document() != before) changed();
        return done;
    } catch (const std::exception& error) {
        tell(error.what(),true);
        return false;
    }
}

bool Editor::write() {
    if (entry_ && !commit()) return false;
    return attempt([&] {
        const auto path = file_.save(edit_->document());
        edit_->mark_saved();
        std::cout << "Saved " << path << std::endl;
        const auto whole = path.string();
        tell("Saved "+(whole.size() <= 80 ? whole : path.filename().string()));
        return true;
    });
}

std::optional<World> Editor::start() const {
    if (!edit_ || !edit_->fit().fits) return std::nullopt;
    auto world = spawned(edit_->document(),assets_);
    world.playing = true;
    return world;
}

Json Editor::describe() const {
    static constexpr const char* panels[] = {"room","object","car","camera"};
    Json view = {{"page","edit"},{"panel",panels[int(panel_)]},{"modified",edit_ && edit_->modified()},{"fits",edit_ && edit_->fit().fits},
                 {"choosing",bool(picker_)},{"typing",bool(entry_)},{"image",nullptr}};
    if (!edit_) return view;
    view["rendering"] = rendering_name(camera_.rendering);
    const bool current = checked_ && checked_->number == number_;
    view["camera"] = current && !checked_->result.image.empty(); // whether the picture is of this start
    view["warnings"] = current ? Json::array() : Json();
    if (current)
        for (const auto& problem : checked_->result.report.at("problems"))
            view["warnings"].push_back(problem.at("message"));
    if (const auto list = rows(); row_ < list.size()) {
        view["selection"] = list[row_].label;
        view["value"] = edit_->text(list[row_]);
    }
    if (panel_ == Panel::object && object_) view["object"] = edit_->objects()[*object_].object->id;
    view["undo"] = edit_->can_undo();
    return view;
}

// Values

std::vector<Editor::Setting> Editor::rows() const { return edit_->settings(panel_,object_); }

void Editor::show_panel(Panel panel) {
    end_entry();
    panel_ = panel;
    row_ = first_row_ = 0;
    car_ = panel == Panel::car || panel == Panel::camera;
}

void Editor::select(std::optional<std::size_t> object) {
    end_entry();
    const bool another = object && panel_ == Panel::object;
    object_ = object;
    // Stay on the same value, to go through several objects.
    if (another) row_ = std::min(row_,rows().size()-1);
    else show_panel(object ? Panel::object : panel_ == Panel::object ? Panel::room : panel_);
}

void Editor::select_car() {
    end_entry();
    object_.reset();
    if (panel_ != Panel::camera) show_panel(Panel::car);
    car_ = true;
}

void Editor::step(int direction, bool repeat) {
    const auto list = rows();
    if (row_ >= list.size()) return;
    const auto& setting = list[row_];
    attempt([&] {
        // A held key is one change for undo.
        if (!repeat) edit_->settle();
        if (!edit_->step(setting,direction,true)) tell(setting.label+" goes "+edit_->limits(setting));
        return true;
    });
}

void Editor::begin_entry(const std::string& first) {
    const auto list = rows();
    if (row_ >= list.size()) return;
    const auto& setting = list[row_];
    if (!edit_->names(setting).empty()) return pick_setting(setting);
    if (setting.kind == Setting::Kind::movable || setting.kind == Setting::Kind::tour ||
        setting.field->type == FieldType::flag || setting.field->type == FieldType::choice) return step(1,false);
    entry_ = Entry{setting,first.empty() ? edit_->exact(setting) : first,first.empty()};
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_StartTextInput();
}

void Editor::end_entry() {
    if (entry_ && SDL_WasInit(SDL_INIT_VIDEO)) SDL_StopTextInput();
    entry_.reset();
}

bool Editor::commit() {
    // What was not touched keeps its exact value, with every digit.
    if (entry_->text == edit_->exact(entry_->setting)) {
        end_entry();
        return true;
    }
    try { edit_->enter(entry_->setting,entry_->text); }
    catch (const std::exception& error) {
        entry_->refusal = error.what();
        entry_->fresh = false;
        return false;
    }
    end_entry();
    changed();
    return true;
}

void Editor::type(const std::string& text) {
    if (!printable(text)) return;
    if (picker_) {
        picker_->search += text;
        search();
    } else if (entry_) {
        if (std::exchange(entry_->fresh,false)) entry_->text.clear();
        if (entry_->text.size()+text.size() <= 100) entry_->text += text;
        entry_->refusal.clear();
    }
}

// Lists

void Editor::show_picker(Picker picker) {
    end_entry();
    picker_ = std::move(picker);
    search();
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_StartTextInput();
    std::vector<std::string> missing;
    for (const auto& choice : picker_->choices)
        if (!thumbnails_.count(picker_->pictures+"/"+choice.name)) missing.push_back(choice.name);
    pictures_.reset();
    if (missing.empty()) return;
    const auto kind = picker_->pictures;
    pictures_ = std::make_unique<PictureList>(std::move(missing),
        [kind,assets=assets_,renderer=own_renderer(2)](const std::string& name, const std::atomic_bool& stop) -> std::optional<DecodedImage> {
        if (kind == "object") return object_picture(*renderer,*assets,name,overview_picture,stop);
        if (kind == "map") {
            const auto scene = name == empty_choice ? empty_room("new") : read_scene(name);
            const auto map = load_configuration(scene,*assets).map;
            return plan_picture(*renderer,*map,room_view(*map,overview_picture),overview_picture,stop);
        }
        // The plain look of a floor is the material called floor without its grain.
        static const std::map<std::string,const char*> looks{{"plain","floor"},{"wood","oiled-oak"},{"carpet","room-carpet"}};
        const auto look = looks.find(name);
        const auto& material = look == looks.end() ? name : std::string(look->second);
        if (!assets->materials.count(material)) return std::nullopt;
        return material_picture(*renderer,*assets,material,overview_picture,stop);
    });
}

void Editor::close_picker() {
    picker_.reset();
    pictures_.reset();
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_StopTextInput();
}

void Editor::search() {
    picker_->shown.clear();
    for (std::size_t i=0;i<picker_->choices.size();++i) {
        const auto& name = picker_->choices[i].name;
        const auto shown = picker_->purpose == Picker::For::map ? fs::path(name).stem().string() : name;
        if (lower(shown).find(lower(picker_->search)) != std::string::npos) picker_->shown.push_back(i);
    }
    picker_->selected = picker_->first = 0;
}

Editor::Picker Editor::object_picker() const {
    Picker picker{Picker::For::object,"Add an object"};
    picker.pictures = "object";
    for (const auto& object : catalog_objects(*assets_)) {
        const auto& box = object.box;
        auto size = [](double low, double high) { return field_number(std::round((high-low)*100)/100); };
        const auto base = size(box.low.x,box.high.x)+" x "+size(box.low.z,box.high.z);
        picker.choices.push_back({object.name,base+(object.solids ? " x "+size(0,box.high.y) : ", not solid")});
    }
    return picker;
}

void Editor::pick_setting(const Setting& setting) {
    auto picker = object_picker();
    picker.purpose = Picker::For::setting;
    picker.setting = setting;
    picker.title = "Replace with another object";
    if (setting.kind != Setting::Kind::object) {
        picker.title = setting.kind == Setting::Kind::floor ? "Choose a floor" : "Choose a material";
        picker.pictures = "material";
        picker.choices.clear();
        for (const auto& name : edit_->names(setting)) picker.choices.push_back({name,""});
    }
    const auto now = edit_->text(setting);
    show_picker(std::move(picker));
    for (std::size_t i=0;i<picker_->shown.size();++i) if (picker_->choices[picker_->shown[i]].name == now) picker_->selected = i;
}

void Editor::move_choice(std::ptrdiff_t by) {
    const auto count = std::ptrdiff_t(picker_->shown.size());
    if (count) picker_->selected = std::size_t(std::clamp<std::ptrdiff_t>(std::ptrdiff_t(picker_->selected)+by,0,count-1));
}

void Editor::chosen(std::string name) {
    const auto purpose = picker_->purpose;
    const auto setting = picker_->setting;
    if (purpose == Picker::For::map) {
        try {
            if (name == empty_choice) open(maps_/(SceneFile(maps_,originals_).free_name("room")+".json"));
            else open(name);
        } catch (const std::exception& error) { tell(error.what(),true); }
        return;
    }
    close_picker();
    if (purpose == Picker::For::setting) attempt([&] { edit_->enter(*setting,name); return true; });
    else attempt([&] {
        const auto added = edit_->add_object(name,view_.center);
        changed();
        select(added);
        return true;
    });
}

// Input

void Editor::perform(int action, bool repeat) {
    notice_.clear();
    if (action == answer_save || action == answer_discard || action == answer_stay) {
        const auto next = quitting_ ? Wish::quit : Wish::leave;
        asking_ = quitting_ = false;
        if (action == answer_discard || (action == answer_save && write())) wish_ = next;
        return;
    }
    if (picker_) {
        if (action >= tile && action < tile+48) {
            const auto at = picker_->first+std::size_t(action-tile);
            if (at < picker_->shown.size()) chosen(picker_->choices[picker_->shown[at]].name);
        } else if (action == leave) {
            close_picker();
            if (!edit_) wish_ = Wish::leave;
        }
        return;
    }
    if (action == SDL_SCANCODE_F2) wish_ = Wish::feedback;
    if (!edit_) return;
    if (action >= row_value && action < panel_tab) {
        const auto row = first_row_+std::size_t(action-row_value)%32;
        if (entry_ && row == row_ && action < row_less) return;
        if (entry_ && !commit()) return;
        row_ = row;
        if (action < row_less) begin_entry();
        else step(action < row_more ? -1 : 1,repeat);
        return;
    }
    if (entry_ && !commit()) return;
    if (!repeat) edit_->settle();
    if (action >= panel_tab && action < tile) return show_panel(Panel(action-panel_tab));
    switch (action) {
    case add_object: show_picker(object_picker()); break;
    case add_box:
        attempt([&] {
            const auto added = edit_->add_box(view_.center);
            changed();
            select(added);
            return true;
        });
        break;
    case undo: case redo:
        attempt([&] {
            if (!(action == undo ? edit_->undo() : edit_->redo())) tell(action == undo ? "Nothing to undo" : "Nothing to redo");
            return true;
        });
        break;
    case save: write(); break;
    case drive:
        if (edit_->fit().fits) wish_ = Wish::drive;
        else tell("The car does not fit at its start. Move it or what is in the way",true);
        break;
    case duplicate:
        if (panel_ == Panel::object && object_) attempt([&] {
            const auto added = edit_->duplicate(*object_);
            changed();
            select(added);
            return true;
        });
        break;
    case erase:
        if (panel_ == Panel::object && object_) attempt([&] {
            const auto name = edit_->objects()[*object_].object->id;
            edit_->remove(*object_);
            select(std::nullopt);
            tell("Deleted "+name+". Ctrl+Z brings it back");
            return true;
        });
        break;
    case whole_room:
        whole_ = true;
        view_ = room_view(*edit_->configuration().map,plan_size);
        break;
    case next_object:
        if (const auto count = edit_->objects().size()) select(object_ && panel_ == Panel::object ? (*object_+1)%count : 0);
        break;
    case other_rendering:
        if (camera_.rendering == Rendering::standard) camera_.rendering = last_camera_;
        else {
            last_camera_ = camera_.rendering;
            camera_.rendering = Rendering::standard;
        }
        ++number_;
        break;
    case leave: ask_or(Wish::leave); break;
    default: break;
    }
}

void Editor::key(const SDL_KeyboardEvent& event) {
    const auto code = event.keysym.scancode;
    const bool chord = event.keysym.mod & (KMOD_CTRL | KMOD_GUI), shift = event.keysym.mod & KMOD_SHIFT, repeat = event.repeat;
    const bool confirm = code == SDL_SCANCODE_RETURN || code == SDL_SCANCODE_KP_ENTER;
    if (asking_) {
        if (repeat) return;
        if (confirm || code == SDL_SCANCODE_S) perform(answer_save);
        if (code == SDL_SCANCODE_D) perform(answer_discard);
        if (code == SDL_SCANCODE_ESCAPE) perform(answer_stay);
        return;
    }
    if (picker_) {
        auto& list = *picker_;
        constexpr int columns = picker_columns, page = picker_columns*picker_rows;
        switch (code) {
        case SDL_SCANCODE_LEFT: move_choice(-1); break;
        case SDL_SCANCODE_RIGHT: move_choice(1); break;
        case SDL_SCANCODE_UP: move_choice(-columns); break;
        case SDL_SCANCODE_DOWN: move_choice(columns); break;
        case SDL_SCANCODE_PAGEUP: move_choice(-page); break;
        case SDL_SCANCODE_PAGEDOWN: move_choice(page); break;
        case SDL_SCANCODE_BACKSPACE:
            if (!list.search.empty()) { list.search.pop_back(); search(); }
            break;
        case SDL_SCANCODE_ESCAPE:
            if (!repeat) perform(leave);
            break;
        default:
            if (confirm && !repeat && list.selected < list.shown.size()) {
                notice_.clear();
                chosen(list.choices[list.shown[list.selected]].name);
            }
        }
        return;
    }
    if (!edit_) return;
    if (entry_) {
        if (code == SDL_SCANCODE_ESCAPE) end_entry();
        else if (code == SDL_SCANCODE_BACKSPACE || code == SDL_SCANCODE_DELETE) {
            if (std::exchange(entry_->fresh,false)) entry_->text.clear();
            else if (!entry_->text.empty()) entry_->text.pop_back();
            entry_->refusal.clear();
        } else if (chord && code == SDL_SCANCODE_S && !repeat) perform(save);
        else if ((confirm || code == SDL_SCANCODE_TAB || code == SDL_SCANCODE_DOWN || code == SDL_SCANCODE_UP) && !repeat && commit()) {
            const auto count = rows().size();
            if (code == SDL_SCANCODE_UP) row_ = row_ ? row_-1 : 0;
            else if (!confirm && row_+1 < count) ++row_;
        }
        return;
    }
    if (chord) {
        if (code == SDL_SCANCODE_Z) perform(shift ? redo : undo,repeat);
        if (repeat) return;
        if (code == SDL_SCANCODE_Y) perform(redo);
        if (code == SDL_SCANCODE_S) perform(save);
        if (code == SDL_SCANCODE_D) perform(duplicate);
        return;
    }
    const auto count = rows().size();
    const auto sign = event.keysym.sym;
    if (count && ((sign >= '0' && sign <= '9') || sign == '-' || sign == '.')) {
        const auto& field = *rows()[row_].field;
        if (field.type == FieldType::number || field.type == FieldType::whole || field.type == FieldType::color) {
            notice_.clear();
            begin_entry(std::string(1,char(sign)));
        }
        return;
    }
    switch (code) {
    case SDL_SCANCODE_UP: if (row_) --row_; break;
    case SDL_SCANCODE_DOWN: if (row_+1 < count) ++row_; break;
    case SDL_SCANCODE_LEFT: case SDL_SCANCODE_RIGHT:
        notice_.clear();
        step(code == SDL_SCANCODE_LEFT ? -1 : 1,repeat);
        break;
    case SDL_SCANCODE_LEFTBRACKET: case SDL_SCANCODE_RIGHTBRACKET: {
        // Counterclockwise from above is positive for an object. A heading grows the other way.
        const double by = (code == SDL_SCANCODE_LEFTBRACKET ? 1 : -1)*pi/12;
        notice_.clear();
        if (!repeat) edit_->settle();
        if (panel_ == Panel::object && object_)
            attempt([&] { edit_->turn(*object_,edit_->objects()[*object_].object->pose.rotation+by,true); return true; });
        else if (car_)
            attempt([&] { edit_->turn_car(edit_->document().at("spawn").at("headingRadians").get<double>()-by,true); return true; });
        break;
    }
    default: break;
    }
    if (repeat) return;
    switch (code) {
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: notice_.clear(); begin_entry(); break;
    case SDL_SCANCODE_TAB: perform(panel_tab+(int(panel_)+(shift ? 3 : 1))%4); break;
    case SDL_SCANCODE_A: perform(add_object); break;
    case SDL_SCANCODE_B: perform(add_box); break;
    case SDL_SCANCODE_N: perform(next_object); break;
    case SDL_SCANCODE_R: perform(drive); break;
    case SDL_SCANCODE_F: perform(whole_room); break;
    case SDL_SCANCODE_G: perform(other_rendering); break;
    case SDL_SCANCODE_DELETE: case SDL_SCANCODE_BACKSPACE: perform(erase); break;
    case SDL_SCANCODE_ESCAPE: perform(leave); break;
    default: break;
    }
}

void Editor::press(SDL_Point point, Uint8 clicks) {
    const auto action = controls_.click(point);
    if (action == SDL_SCANCODE_F1) { controls_.key(action); return; }
    if (action != SDL_SCANCODE_UNKNOWN) { perform(int(action)); return; }
    if (asking_ || picker_ || !edit_ || !SDL_PointInRect(&point,&plan_area)) return;
    if (entry_ && !commit()) return;
    notice_.clear();
    edit_->settle();
    const auto near = [&](const SDL_FPoint& p) { return std::hypot(p.x-point.x,p.y-point.y) <= 11; };
    const auto at = on_floor(point);
    if (const auto handle = turn_handle(); handle && near(*handle)) {
        // The Object tab remembers its selection while a different tab is active.
        drag_ = Drag{car_ ? Drag::Kind::turn_car : Drag::Kind::turn_object,point};
        return;
    }
    const auto corners = size_handles();
    for (std::size_t i=0;i<corners.size();++i)
        if (near(corners[i])) {
            drag_ = Drag{Drag::Kind::size,point,{},false,int(i)};
            return;
        }
    const auto car = edit_->spawn();
    const double size = edit_->configuration().vehicle.radius/body_radius, reach = 4/scale();
    const Vec from{at.x-car.position.x,at.z-car.position.z};
    const double ahead = from.x*car.direction.x+from.z*car.direction.z, left = from.x*car.direction.z-from.z*car.direction.x;
    if (std::abs(ahead) <= body_half_length*size+reach && std::abs(left) <= body_half_width*size+reach) {
        select_car();
        drag_ = Drag{Drag::Kind::car,point,from};
    } else if (const auto object = edit_->object_at(at,reach)) {
        select(object);
        const auto middle = edit_->objects()[*object].object->pose.position;
        drag_ = Drag{Drag::Kind::object,point,{at.x-middle.x,at.z-middle.z}};
    } else {
        if (panel_ == Panel::object) select(std::nullopt);
        if (clicks > 1) perform(whole_room);
        else drag_ = Drag{Drag::Kind::pan,point,at};
    }
}

void Editor::move(SDL_Point point, bool held) {
    if (!edit_ || picker_ || asking_ || controls_.open) return;
    if (!held) {
        if (drag_) { drag_.reset(); edit_->settle(); }
        hovered_.reset();
        if (SDL_PointInRect(&point,&plan_area)) hovered_ = edit_->object_at(on_floor(point),4/scale());
        return;
    }
    if (!drag_) return;
    // A click with an unsteady hand moves nothing.
    if (!drag_->begun && std::hypot(point.x-drag_->from.x,point.y-drag_->from.y) < 4) return;
    drag_->begun = true;
    const bool fine = SDL_GetModState() & KMOD_SHIFT;
    const auto at = on_floor(point);
    const auto turned = [&](double radians) { return fine ? radians : std::round(radians/(pi/12))*pi/12; };
    switch (drag_->kind) {
    case Drag::Kind::pan:
        whole_ = false;
        view_.center = {view_.center.x-(at.x-drag_->grab.x),view_.center.z-(at.z-drag_->grab.z)};
        return;
    case Drag::Kind::car:
        attempt([&] { edit_->move_car({snapped(at.x-drag_->grab.x,fine),snapped(at.z-drag_->grab.z,fine)},true); return true; });
        return;
    case Drag::Kind::turn_car: {
        const auto middle = edit_->spawn().position;
        attempt([&] { edit_->turn_car(turned(std::atan2(at.z-middle.z,at.x-middle.x)),true); return true; });
        return;
    }
    default: break;
    }
    if (!object_) return;
    const auto& pose = edit_->objects()[*object_].object->pose;
    if (drag_->kind == Drag::Kind::object)
        attempt([&] { edit_->move(*object_,{snapped(at.x-drag_->grab.x,fine),snapped(at.z-drag_->grab.z,fine)},true); return true; });
    else if (drag_->kind == Drag::Kind::turn_object)
        attempt([&] { edit_->turn(*object_,turned(std::atan2(pose.position.x-at.x,pose.position.z-at.z)),true); return true; });
    else {
        // The opposite corner stays where it is.
        const auto& entry = edit_->entry(*object_);
        const double sx = drag_->corner == 0 || drag_->corner == 3 ? -1 : 1, sz = drag_->corner < 2 ? -1 : 1;
        const double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
        const Vec fixed{-sx*entry.at("width").get<double>()/2,-sz*entry.at("depth").get<double>()/2};
        const Vec q = rotate({at.x-pose.position.x,at.z-pose.position.z},c,-s);
        const double width = std::max(grid,snapped(sx*(q.x-fixed.x),fine)), depth = std::max(grid,snapped(sz*(q.z-fixed.z),fine));
        const Vec middle = rotate({fixed.x+sx*width/2,fixed.z+sz*depth/2},c,s);
        attempt([&] { edit_->resize(*object_,{pose.position.x+middle.x,pose.position.z+middle.z},width,depth,true); return true; });
    }
}

void Editor::wheel(int by) {
    if (!by || asking_ || controls_.open) return;
    const auto point = controls_.pointer;
    if (picker_) {
        const auto rows = (picker_->shown.size()+picker_columns-1)/picker_columns;
        const auto last = rows > picker_rows ? (rows-picker_rows)*picker_columns : 0;
        picker_->first = by > 0 ? picker_->first-std::min<std::size_t>(picker_->first,picker_columns)
                                : std::min<std::size_t>(picker_->first+picker_columns,last);
        picker_->selected = std::clamp(picker_->selected,picker_->first,
                                       std::min(picker_->first+picker_columns*picker_rows,std::max<std::size_t>(1,picker_->shown.size()))-1);
    } else if (!edit_) return;
    else if (SDL_PointInRect(&point,&plan_area)) {
        // The point under the pointer stays where it is.
        const auto at = on_floor(point);
        const double whole = room_view(*edit_->configuration().map,plan_size).width;
        const double width = std::clamp(view_.width*(by > 0 ? .8 : 1.25),std::min(1.,whole),2*whole), share = width/view_.width;
        view_ = {{at.x+(view_.center.x-at.x)*share,at.z+(view_.center.z-at.z)*share},width};
        whole_ = false;
    } else if (point.x >= plan_area.x+plan_area.w) {
        end_entry();
        const auto count = rows().size();
        if (by > 0) row_ = row_ ? row_-1 : 0;
        else if (row_+1 < count) ++row_;
    }
}

void Editor::handle(const SDL_Event& event) {
    switch (event.type) {
    case SDL_TEXTINPUT: type(event.text.text); break;
    case SDL_KEYDOWN: {
        const auto code = event.key.keysym.scancode;
        // A shortcut may replace or delete the object being dragged. Never
        // apply a later pointer event to whatever took its place.
        if (drag_ && code != SDL_SCANCODE_LSHIFT && code != SDL_SCANCODE_RSHIFT) {
            drag_.reset();
            edit_->settle();
        }
        // A slash can belong to a name. Lists and questions have no other controls.
        const bool menu = !asking_ && !picker_ && (!entry_ || code == SDL_SCANCODE_F1);
        if (!menu || event.key.repeat || !controls_.key(code)) key(event.key);
        break;
    }
    case SDL_MOUSEMOTION: move({event.motion.x,event.motion.y},event.motion.state & SDL_BUTTON_LMASK); break;
    case SDL_MOUSEBUTTONDOWN:
        if (event.button.button == SDL_BUTTON_LEFT) press({event.button.x,event.button.y},event.button.clicks);
        break;
    case SDL_MOUSEBUTTONUP:
        if (event.button.button == SDL_BUTTON_LEFT && drag_) {
            drag_.reset();
            if (edit_) edit_->settle();
        }
        break;
    case SDL_MOUSEWHEEL: wheel(event.wheel.y); break;
    case SDL_DROPFILE: {
        std::unique_ptr<char,decltype(&SDL_free)> file(event.drop.file,SDL_free);
        if (!file || asking_) break;
        if (edit_ && edit_->modified()) tell("Save this map or leave it before you open another one",true);
        else
            try { open(file.get()); } catch (const std::exception& error) { tell(error.what(),true); }
        break;
    }
    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST && drag_) {
            drag_.reset();
            if (edit_) edit_->settle();
        }
        break;
    default: break;
    }
}

// Pictures and checks

void Editor::upload(Texture& texture, const DecodedImage& picture) {
    texture = canvas_.texture(picture.size.width,picture.size.height,SDL_PIXELFORMAT_RGB24);
    if (SDL_UpdateTexture(texture.get(),nullptr,picture.rgb.data(),3*picture.size.width) < 0) throw std::runtime_error(SDL_GetError());
}

void Editor::update() {
    // Feedback stops the text input when it closes.
    if ((entry_ || picker_) && SDL_WasInit(SDL_INIT_VIDEO) && !SDL_IsTextInputActive()) SDL_StartTextInput();
    if (pictures_) {
        const bool done = !pictures_->busy();
        for (const auto& [name,picture] : pictures_->take()) {
            auto texture = Texture{nullptr,SDL_DestroyTexture};
            upload(texture,picture);
            thumbnails_.insert_or_assign((picker_ ? picker_->pictures : "")+"/"+name,std::move(texture));
        }
        if (done) pictures_.reset();
    }
    if (!edit_) return;
    const auto& map = edit_->configuration().map;
    const auto same_view = [](const PlanView& a, const PlanView& b) { return a.center.x == b.center.x && a.center.z == b.center.z && a.width == b.width; };
    const bool sharp = !(drag_ && drag_->begun);
    if (requested_map_ != map || !same_view(requested_view_,view_) || sharp != requested_sharp_) {
        requested_map_ = map;
        requested_view_ = view_;
        requested_sharp_ = sharp;
        planner_.request({map,view_,sharp ? plan_size : ImageSize{plan_size.width/2,plan_size.height/2}});
    }
    if (requested_check_ != number_) {
        requested_check_ = number_;
        checker_.request({number_,edit_->document(),camera_});
    }
    if (auto shown = planner_.take()) {
        upload(plan_,shown->picture);
        SDL_SetTextureColorMod(plan_.get(),176,176,176); // so that lines stand out
        shown_view_ = shown->plan.view;
    }
    if (auto checked = checker_.take(); checked && checked->number == number_) {
        const auto& image = checked->result.image;
        if (image.empty()) front_.reset();
        else upload(front_,read_jpeg(image));
        checked_ = std::move(checked);
    }
}

bool Editor::settled() const {
    if (pictures_) return false;
    return !edit_ || (requested_map_ == edit_->configuration().map && requested_check_ == number_ && !planner_.busy() && !checker_.busy() &&
                      requested_view_.width == view_.width && requested_view_.center.x == view_.center.x && requested_view_.center.z == view_.center.z);
}

void Editor::refresh_outlines() {
    const auto& map = edit_->configuration().map;
    if (outlined_ == map) return;
    outlined_ = map;
    outlines_.clear();
    const auto band = body_band(edit_->spawn(),edit_->configuration().vehicle,*map);
    for_each_solid(*map,[&](const ObjectInstance&, const Solid& solid) {
        const Vec middle = solid.pose.position;
        const double c = std::cos(solid.pose.rotation), s = std::sin(solid.pose.rotation);
        const double x = solid.shape.width/2, z = solid.shape.depth/2;
        Outline outline{{},intersects(solid,band)};
        const auto add = [&](Vec p) {
            p = rotate(p,c,s);
            outline.points.push_back({middle.x+p.x,middle.z+p.z});
        };
        if (solid.shape.circular) for (int i=0;i<=24;++i) add({x*std::cos(i*pi/12),x*std::sin(i*pi/12)});
        else for (const Vec corner : {Vec{-x,-z},{x,-z},{x,z},{-x,z},{-x,-z}}) add(corner);
        outlines_.push_back(std::move(outline));
    });
}
}
