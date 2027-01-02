#include "lab/desktop/editor.hpp"
#include "lab/floor_plan.hpp"
#include "physics/vehicle.hpp"
#include <algorithm>
#include <cmath>

namespace sim::lab {
namespace {
using namespace palette;
namespace fs = std::filesystem;

constexpr Rect front_area{880,76,376,282}, panel_area{880,388,376,388}, question{440,300,400,184};
constexpr int row_height = 28, rows_end = 732, buttons_y = 698;
constexpr Rect choices{24,84,1232,696};
constexpr int tile_width = 168, tile_height = 126, tile_step_x = 177, tile_step_y = 174;

Color faded(Color tone, int alpha) { tone.a = Uint8(alpha); return tone; }

// A button that also teaches its key.
void key_button(Canvas& c, Controls& controls, Rect box, std::string_view label, std::string_view key, int action) {
    controls.button(c,box,"",SDL_Scancode(action));
    c.text(box.x+12,box.y+(box.h-15)/2,label,13,light);
    c.right(box.x+box.w-12,box.y+(box.h-15)/2,key,13,grey);
}

// Without anything to do it stays in its place, but takes no click.
void plain_button(Canvas& c, Controls& controls, Rect box, std::string_view label, int action, bool enabled = true) {
    if (enabled) return controls.button(c,box,label,SDL_Scancode(action));
    c.button(box,"");
    c.center(box,label,13,edge);
}

void dot(Canvas& c, int x, int y, Color color, std::string_view text, int width) {
    c.circle(x+5,y+8,4,color);
    c.fit(x+20,y,width-20,text,13,light);
}
}

double Editor::scale() const { return plan_area.w/view_.width; }

SDL_FPoint Editor::on_plan(Vec p) const {
    return {float(plan_area.x+plan_area.w/2.+(p.x-view_.center.x)*scale()),float(plan_area.y+plan_area.h/2.+(p.z-view_.center.z)*scale())};
}

Vec Editor::on_floor(SDL_Point point) const {
    return {view_.center.x+(point.x-plan_area.x-plan_area.w/2.)/scale(),view_.center.z+(point.y-plan_area.y-plan_area.h/2.)/scale()};
}

// Outside the selected object or ahead of the car, at a fixed distance on screen.
std::optional<SDL_FPoint> Editor::turn_handle() const {
    if (!edit_) return std::nullopt;
    const double away = 28/scale();
    if (panel_ == Panel::object && object_) {
        const auto& placed = edit_->objects()[*object_];
        const auto& pose = placed.object->pose;
        const Vec p = rotate({0,placed.box.low.z-away},std::cos(pose.rotation),std::sin(pose.rotation));
        return on_plan({pose.position.x+p.x,pose.position.z+p.z});
    }
    if (!car_) return std::nullopt;
    const auto car = edit_->spawn();
    const double ahead = body_half_length*edit_->configuration().vehicle.radius/body_radius+away;
    return on_plan({car.position.x+ahead*car.direction.x,car.position.z+ahead*car.direction.z});
}

// The corners of a box. Objects of the catalog have a fixed size.
std::vector<SDL_FPoint> Editor::size_handles() const {
    std::vector<SDL_FPoint> handles;
    if (!edit_ || panel_ != Panel::object || !object_ || !edit_->entry(*object_).contains("width")) return handles;
    for (const Vec corner : edit_->objects()[*object_].corners()) handles.push_back(on_plan(corner));
    return handles;
}

void Editor::draw() {
    if (picker_) draw_picker();
    else if (edit_) {
        refresh_outlines();
        draw_header();
        draw_plan();
        draw_front();
        draw_panel();
        draw_status();
    }
    if (asking_) draw_question();
    else if (!picker_) draw_controls();
}

void Editor::draw_header() {
    auto& c = canvas_;
    const auto name = edit_->document().at("scenarioId").get<std::string>();
    c.fit(24,20,300,name,20,light);
    const auto& path = file_.path();
    const auto state = !path ? "Not saved yet" : path->filename().string()+(edit_->modified() ? ", not saved" : ", saved");
    c.fit(24,48,300,state,12,!path || edit_->modified() ? gold : grey);
    key_button(c,controls_,{336,20,152,40},"Add object","A",add_object);
    key_button(c,controls_,{494,20,126,40},"Add box","B",add_box);
    plain_button(c,controls_,{716,20,72,40},"Undo",undo,edit_->can_undo());
    plain_button(c,controls_,{792,20,72,40},"Redo",redo,edit_->can_redo());
    plain_button(c,controls_,{880,20,72,40},"Save",save);
    key_button(c,controls_,{956,20,94,40},"Drive","R",drive);
}

void Editor::draw_plan() {
    auto& c = canvas_;
    c.fill(plan_area,ink);
    c.clip(&plan_area);
    if (plan_) {
        // The picture may be of an earlier view. Put it where it belongs in this one.
        const double w = shown_view_.width*scale(), h = w*plan_area.h/plan_area.w;
        const auto middle = on_plan(shown_view_.center);
        c.image(plan_.get(),{int(std::lround(middle.x-w/2)),int(std::lround(middle.y-h/2)),int(std::lround(w)),int(std::lround(h))});
    }
    const auto& map = *edit_->configuration().map;
    const double step = [&] { for (double size : {.1,.25,.5,1.,2.,5.,10.,20.,50.}) if (size*scale() >= 44) return size; return 100.; }();
    const auto low = on_plan({-map.columns/2,-map.rows/2}), high = on_plan({map.columns/2,map.rows/2});
    const auto lines = [&](double from, double to, auto&& draw) {
        for (int i=int(std::ceil(from/step-1e-9));i*step<=to+1e-9;++i) draw(i*step);
    };
    const Vec corner = on_floor({plan_area.x,plan_area.y}), end = on_floor({plan_area.x+plan_area.w,plan_area.y+plan_area.h});
    lines(std::max(corner.x,-map.columns/2),std::min(end.x,map.columns/2),[&](double x) {
        const auto at = on_plan({x,0});
        c.stroke({{at.x,low.y},{at.x,high.y}},1,faded(light,x == 0 ? 56 : 24));
        const auto text = field_number(x);
        c.text(int(at.x)-c.measure(text,11)/2,plan_area.y+5,text,11,faded(light,150));
    });
    lines(std::max(corner.z,-map.rows/2),std::min(end.z,map.rows/2),[&](double z) {
        const auto at = on_plan({0,z});
        c.stroke({{low.x,at.y},{high.x,at.y}},1,faded(light,z == 0 ? 56 : 24));
        c.text(plan_area.x+6,int(at.y)-5,field_number(z),11,faded(light,150));
    });
    c.stroke({low,{high.x,low.y},high,{low.x,high.y},low},1,faded(light,70));
    for (const bool blocks : {false,true})
        for (const auto& outline : outlines_) {
            if (outline.blocks != blocks) continue;
            std::vector<SDL_FPoint> points;
            for (const Vec p : outline.points) points.push_back(on_plan(p));
            c.stroke(points,1.2f,faded(light,blocks ? 170 : 60));
        }
    draw_car();
    draw_selection();
    c.clip(nullptr);
    c.outline(plan_area,edge);
}

void Editor::draw_selection() {
    auto& c = canvas_;
    const auto outline = [&](std::size_t index, Color tone, float width) {
        std::vector<SDL_FPoint> points;
        for (const Vec p : edit_->objects()[index].corners()) points.push_back(on_plan(p));
        points.push_back(points.front());
        c.stroke(points,width+2.5f,faded(ink,140));
        c.stroke(points,width,tone);
    };
    const auto& fit = edit_->fit();
    if (!fit.fits)
        for (std::size_t i=0;i<edit_->objects().size();++i)
            if (edit_->objects()[i].object->id == fit.in_the_way) outline(i,coral,2);
    const bool selected = panel_ == Panel::object && object_;
    if (hovered_ && !drag_ && !(selected && *hovered_ == *object_)) outline(*hovered_,light,1.4f);
    if (selected) outline(*object_,gold,2);
    const auto handle = [&](const SDL_FPoint& p) {
        c.circle(int(std::lround(p.x)),int(std::lround(p.y)),6,ink);
        c.circle(int(std::lround(p.x)),int(std::lround(p.y)),4,gold);
    };
    if (const auto turn = turn_handle()) {
        const auto middle = selected ? on_plan(edit_->objects()[*object_].object->pose.position) : on_plan(edit_->spawn().position);
        const double length = std::hypot(turn->x-middle.x,turn->y-middle.y);
        // Start outside of the object, so that the line does not cross it.
        const float share = float(length > 34 ? 1-26/length : 0);
        c.stroke({{middle.x+(turn->x-middle.x)*share,middle.y+(turn->y-middle.y)*share},*turn},1.5f,gold);
        handle(*turn);
    }
    for (const auto& corner : size_handles()) handle(corner);

    // The name of what the pointer is over, or the place of what it drags.
    std::string text;
    if (drag_ && drag_->begun && drag_->kind != Drag::Kind::pan) {
        const bool car = drag_->kind == Drag::Kind::car || drag_->kind == Drag::Kind::turn_car;
        if (!car && !selected) return;
        const auto& object = car ? edit_->spawn().position : edit_->objects()[*object_].object->pose.position;
        text = "X "+decimal_text(object.x,2)+"   Z "+decimal_text(object.z,2);
        if (drag_->kind == Drag::Kind::size) {
            const auto& entry = edit_->entry(*object_);
            text = decimal_text(entry.at("width").get<double>(),2)+" x "+decimal_text(entry.at("depth").get<double>(),2)+" U";
        } else if (drag_->kind == Drag::Kind::turn_object || drag_->kind == Drag::Kind::turn_car) {
            const auto list = edit_->settings(car ? Panel::car : Panel::object,object_);
            for (const auto& setting : list) if (setting.label == "Heading" || setting.label == "Turned left") text = edit_->text(setting);
        }
    } else if (hovered_) text = edit_->objects()[*hovered_].object->id;
    if (text.empty() || controls_.pointer.x < 0) return;
    const int width = std::min(plan_area.w-8,c.measure(text,12)+16);
    const int x = std::min(controls_.pointer.x+16,plan_area.x+plan_area.w-width-4), y = std::min(controls_.pointer.y+14,plan_area.y+plan_area.h-28);
    c.fill({x,y,width,24},veil);
    c.fit(x+8,y+6,width-16,text,12,light);
}

void Editor::draw_car() {
    auto& c = canvas_;
    const auto car = edit_->spawn();
    const auto& settings = edit_->configuration().vehicle;
    const auto at = [&](double ahead, double left) {
        const Vec d = car.direction;
        return on_plan({car.position.x+ahead*d.x+left*d.z,car.position.z+ahead*d.z-left*d.x});
    };
    if (edit_->document().contains("tour")) {
        // Drives begin at the spawn. Only the camera tour and the server mind this one.
        const auto& tour = edit_->document().at("tour");
        const double heading = tour.at("headingRadians").get<double>();
        draw_body({{tour.at("x").get<double>(),tour.at("z").get<double>()},{std::cos(heading),std::sin(heading)}},faded(light,110));
    }
    if (panel_ == Panel::camera) {
        // What the front camera can see across, up to the edge of the plan.
        const double half = edit_->view_across()*pi/360, reach = 2*view_.width;
        for (double side : {-1.,1.}) c.stroke({at(0,0),at(reach*std::cos(half),side*reach*std::sin(half))},1.5f,faded(light,150));
    } else if (panel_ == Panel::car && settings.max_steering_angle > 0) {
        // Stop at the last possible visible chord. A nearly straight car
        // can have a turning radius far outside the range of screen points.
        const double curvature = std::tan(settings.max_steering_angle)/settings.wheelbase;
        const double reach = view_.width+std::hypot(car.position.x-view_.center.x,car.position.z-view_.center.z);
        const double sweep = 2*std::asin(std::min(1.,reach*curvature/2));
        for (double side : {-1.,1.}) {
            std::vector<SDL_FPoint> way;
            for (int i=0;i<=32 && curvature > 0;++i) {
                const double half = sweep*i/64, chord = 2*std::sin(half)/curvature;
                way.push_back(at(chord*std::cos(half),side*chord*std::sin(half)));
            }
            c.stroke(way,1.5f,faded(light,120));
        }
    }
    draw_body(car,edit_->fit().fits ? mint : coral);
}

void Editor::draw_body(const VehiclePose& pose, Color tone) {
    const double size = edit_->configuration().vehicle.radius/body_radius, l = body_half_length*size, w = body_half_width*size;
    const auto at = [&](double ahead, double left) {
        const Vec d = pose.direction;
        return on_plan({pose.position.x+ahead*d.x+left*d.z,pose.position.z+ahead*d.z-left*d.x});
    };
    for (const bool under : {true,false})
        for (const auto& line : {std::vector<SDL_FPoint>{at(l,w),at(-l,w),at(-l,-w),at(l,-w),at(l,w)},
                                 std::vector<SDL_FPoint>{at(.25*l,.55*w),at(.75*l,0),at(.25*l,-.55*w)}})
            canvas_.stroke(line,under ? 5.f : 2.2f,under ? faded(ink,tone.a*2/3) : tone);
}

void Editor::draw_front() {
    auto& c = canvas_;
    c.fill(front_area,panel);
    const bool fits = edit_->fit().fits;
    if (!fits) c.center(front_area,"No camera while the car does not fit",13,grey);
    else if (front_) c.image(front_.get(),front_area);
    c.outline(front_area,edge);
    const bool current = checked_ && checked_->number == number_;
    const char* status = !fits || (current && !front_) ? "Front camera unavailable" :
                         current ? "Front camera at the start" : "Front camera, updating";
    c.text(front_area.x,366,status,12,grey);
    const Rect mode{front_area.x+front_area.w-128,360,128,24};
    if (controls_.hovered(mode)) c.fill(mode,raised);
    const char* name = camera_.rendering == Rendering::standard ? "Standard" : camera_.rendering == Rendering::picar_v1 ? "PiCar V1" : "PiCar";
    c.right(mode.x+mode.w-4,366,std::string(name)+"   G",12,controls_.hovered(mode) ? light : grey);
    controls_.bind(mode,SDL_Scancode(other_rendering));
}

void Editor::draw_panel() {
    auto& c = canvas_;
    static constexpr const char* names[] = {"Room","Object","Car","Camera"};
    for (int i=0;i<4;++i) {
        const Rect tab{panel_area.x+94*i,panel_area.y,94,34};
        const bool selected = i == int(panel_), hot = controls_.hovered(tab);
        if (hot) c.fill(tab,raised);
        c.center(tab,names[i],14,selected || hot ? light : grey);
        c.fill({tab.x,tab.y+tab.h-2,tab.w,2},selected ? light : edge);
        controls_.bind(tab,SDL_Scancode(panel_tab+i));
    }
    int y = panel_area.y+42;
    for (const auto& fact : edit_->facts(panel_,object_)) {
        c.fit(panel_area.x+12,y,panel_area.w-24,fact,12,grey);
        y += 18;
    }
    const auto list = rows();
    if (panel_ == Panel::object && !object_) {
        const std::string help = "Click an object on the plan, or press N.\nA adds one from the catalog, and B a box.";
        for (const auto& line : c.wrap(help,13,panel_area.w-24)) {
            c.text(panel_area.x+12,y+6,line,13,grey);
            y += 22;
        }
        return;
    }
    const int end = panel_ == Panel::object ? buttons_y-6 : rows_end;
    const auto visible = std::size_t(std::max(1,(end-y)/row_height));
    const auto last = list.size() > visible ? list.size()-visible : 0;
    first_row_ = std::clamp(first_row_,row_ >= visible ? row_-visible+1 : 0,std::min(row_,last));
    for (std::size_t i=first_row_;i<std::min(list.size(),first_row_+visible);++i)
        draw_row(list[i],i,{panel_area.x,y+int(i-first_row_)*row_height,panel_area.w-(last ? 8 : 0),row_height});
    if (last) {
        const int track = int(visible)*row_height, size = std::max(16,int(track*visible/list.size()));
        c.fill({panel_area.x+panel_area.w-4,y,4,track},panel);
        c.fill({panel_area.x+panel_area.w-4,y+int((track-size)*first_row_/last),4,size},edge);
    }
    if (panel_ == Panel::object) {
        plain_button(c,controls_,{panel_area.x,buttons_y,184,32},"Duplicate",duplicate);
        plain_button(c,controls_,{panel_area.x+192,buttons_y,184,32},"Delete",erase);
    }
    // What the selected value means and takes.
    if (row_ >= list.size()) return;
    const auto& setting = list[row_];
    const auto limits = edit_->limits(setting);
    const bool refused = entry_ && !entry_->refusal.empty();
    int line = rows_end+6;
    const auto key = setting.at.back();
    const char* about = key == "headingRadians" ? "0 deg east, -90 north, 90 south" :
                        key == "radius" ? "Bumper to bumper. Width scales with length" :
                        key == "speedUnitsPerFrame" ? "Full throttle at the current step rate" : setting.field->about;
    const auto lines = c.wrap(refused ? entry_->refusal : about,12,panel_area.w-24);
    for (std::size_t i=0;i<std::min<std::size_t>(lines.size(),2);++i,line+=17)
        c.text(panel_area.x+12,line,lines[i],12,refused ? coral : grey);
    c.fit(panel_area.x+12,line,panel_area.w-24,entry_ ? "Enter sets it, Esc keeps "+edit_->text(setting)
                                                      : limits.empty() ? "" : "Takes "+limits,12,grey);
}

void Editor::draw_row(const Setting& setting, std::size_t index, Rect box) {
    auto& c = canvas_;
    const int i = int(index-first_row_);
    const bool selected = index == row_, typing = selected && entry_.has_value();
    if (selected) c.fill(box,raised);
    c.text(box.x+12,box.y+(box.h-15)/2,setting.label,13,selected ? light : grey);
    const Rect value{box.x+150,box.y,box.w-150-56,box.h};
    if (typing) {
        c.fill({value.x,value.y+2,box.x+box.w-value.x-4,value.h-4},ink);
        c.outline({value.x,value.y+2,box.x+box.w-value.x-4,value.h-4},entry_->refusal.empty() ? light : coral);
        // Show the end of a long text, where the typing happens.
        std::string_view text = entry_->text;
        const int room = box.x+box.w-value.x-24;
        // Imported labels may be much longer than a typed value.
        int width = 0;
        auto first = text.size();
        while (first) {
            const int advance = c.measure(text.substr(first-1,1),13);
            if (width+advance > room) break;
            width += advance;
            --first;
        }
        text.remove_prefix(first);
        if (entry_->fresh && width) c.fill({value.x+7,value.y+5,width+4,value.h-10},edge);
        c.text(value.x+9,value.y+(value.h-15)/2,text,13,light);
        c.fill({value.x+10+width,value.y+6,1,value.h-12},light);
        return;
    }
    const bool hot = controls_.hovered(value);
    if (hot) c.fill(value,edge);
    const auto text = edit_->text(setting);
    int x = value.x+9, size = 13;
    if (const auto rgb = edit_->color(setting)) {
        size = 12;
        c.fill({x,value.y+7,14,14},{Uint8((*rgb)[0]),Uint8((*rgb)[1]),Uint8((*rgb)[2]),255});
        c.outline({x,value.y+7,14,14},grey);
        x += 22;
    }
    c.fit(x,value.y+(value.h-15)/2,value.x+value.w-x,text,size,light);
    controls_.bind(value,SDL_Scancode(row_value+i));
    if (setting.step == 0 && edit_->names(setting).empty() && setting.field->type == FieldType::text) return;
    const bool amount = setting.step != 0;
    for (const int by : {-1,1}) {
        const Rect arrow{box.x+box.w-56+(by > 0 ? 28 : 0),box.y,28,box.h};
        const bool over = controls_.hovered(arrow);
        if (over) c.fill(arrow,edge);
        c.center(arrow,by < 0 ? (amount ? "-" : "<") : (amount ? "+" : ">"),14,selected || over ? light : grey);
        controls_.bind(arrow,SDL_Scancode((by < 0 ? row_less : row_more)+i));
    }
}

void Editor::draw_status() {
    auto& c = canvas_;
    const auto& fit = edit_->fit();
    const int y = plan_area.y+plan_area.h+10;
    if (fit.fits) dot(c,plan_area.x,y,mint,"The car fits, with "+decimal_text(fit.gap,2)+" U to "+fit.nearest,plan_area.w);
    else dot(c,plan_area.x,y,coral,"The car does not fit at its start. In the way: "+fit.in_the_way,plan_area.w);
    // The same warnings as native-sim-check gives.
    int line = y+22;
    if (checked_ && checked_->number == number_)
        for (const auto& problem : checked_->result.report.at("problems")) {
            if (problem.at("code") == "spawn" || line > y+22) continue;
            const auto more = checked_->result.report.at("problems").size()-1;
            dot(c,plan_area.x,line,gold,problem.at("message").get<std::string>()+(more ? " (+"+std::to_string(more)+")" : ""),plan_area.w);
            line += 22;
        }
    if (notice_.empty()) return;
    const int width = std::min(plan_area.w-32,c.measure(notice_,13)+40);
    const Rect box{plan_area.x+(plan_area.w-width)/2,plan_area.y+plan_area.h-56,width,36};
    c.fill(box,veil);
    c.outline(box,trouble_ ? coral : edge);
    c.fit(box.x+20,box.y+10,width-36,notice_,13,light);
}

void Editor::draw_picker() {
    auto& c = canvas_;
    auto& list = *picker_;
    c.text(24,24,list.title,20,light);
    const std::string help = list.pictures == "object" ? ". Sizes are width x depth x height in U" : "";
    c.fit(24,52,1012,list.search.empty() ? "Type to search, Enter to choose"+help : "Search: "+list.search+"_",13,list.search.empty() ? grey : light);
    plain_button(c,controls_,{1056,20,144,40},"Close",leave);
    // A cut name or size would be of no use in a scenario file.
    const auto label = [&](int x, int y, const std::string& text, int size, Color tone) {
        const int whole = size;
        while (size > 10 && c.measure(text,size) > tile_width) --size;
        c.fit(x,y+(whole-size)/2,tile_width,text,size,tone);
    };
    const auto per_page = std::size_t(picker_columns*picker_rows);
    if (list.selected < list.first) list.first = list.selected/picker_columns*picker_columns;
    if (list.selected >= list.first+per_page) list.first = (list.selected/picker_columns-picker_rows+1)*picker_columns;
    if (list.shown.empty()) c.text(24,100,"Nothing has this in its name",14,grey);
    for (std::size_t i=list.first;i<std::min(list.shown.size(),list.first+per_page);++i) {
        const auto& choice = list.choices[list.shown[i]];
        const int at = int(i-list.first);
        const Rect box{choices.x+at%picker_columns*tile_step_x,choices.y+at/picker_columns*tile_step_y,tile_width,tile_height};
        const Rect whole{box.x-4,box.y-4,box.w+8,box.h+46};
        const bool selected = i == list.selected, hot = controls_.hovered(whole);
        if (selected || hot) c.fill(whole,raised);
        c.fill(box,panel);
        if (const auto picture = thumbnails_.find(list.pictures+"/"+choice.name); picture != thumbnails_.end()) c.image(picture->second.get(),box);
        if (selected) c.outline(whole,light);
        const auto name = list.purpose == Picker::For::map ? fs::path(choice.name).stem().string() : choice.name;
        label(box.x,box.y+box.h+5,name,13,light);
        label(box.x,box.y+box.h+22,choice.caption,11,grey);
        controls_.bind(whole,SDL_Scancode(tile+at));
    }
    if (list.shown.size() > per_page)
        c.right(1256,784,std::to_string(list.first+1)+" to "+std::to_string(std::min(list.shown.size(),list.first+per_page))+" of "+
                         std::to_string(list.shown.size()),11,grey);
    if (!notice_.empty()) {
        const int width = std::min(1200,c.measure(notice_,13)+40);
        const Rect box{640-width/2,732,width,36};
        c.fill(box,ink);
        c.outline(box,coral);
        c.fit(box.x+20,box.y+10,width-36,notice_,13,light);
    }
}

void Editor::draw_question() {
    auto& c = canvas_;
    // Nothing behind the question takes a click.
    controls_.clear();
    c.fill({0,0,Canvas::width,Canvas::height},veil);
    c.fill(question,panel);
    c.outline(question,grey);
    c.text(question.x+24,question.y+24,"Save the changes?",17,light);
    c.fit(question.x+24,question.y+54,question.w-48,edit_->document().at("scenarioId").get<std::string>(),13,grey);
    key_button(c,controls_,{question.x+24,question.y+84,170,36},"Save","Enter",answer_save);
    key_button(c,controls_,{question.x+206,question.y+84,170,36},"Discard","D",answer_discard);
    key_button(c,controls_,{question.x+24,question.y+128,352,36},"Keep editing","Esc",answer_stay);
}

void Editor::draw_controls() {
    controls_.launcher(canvas_);
    if (!controls_.open) return;
    std::vector<Controls::Item> items{
        {"Move, or look around","Drag"},{"Turn or resize","Drag a yellow dot"},{"Off the grid","Shift"},{"Zoom","Wheel"},
        {"Whole room","F",SDL_Scancode(whole_room)},
        {"Next object","N",SDL_Scancode(next_object)},{"Turn by 15 degrees","[ and ]"},
        {"Duplicate","Ctrl D",SDL_Scancode(duplicate)},{"Delete","Del",SDL_Scancode(erase)},
        {"Choose a value","Up / Down"},{"Change it","Left / Right"},{"Type a value","Enter"},
        {"Next panel","Tab",SDL_Scancode(panel_tab+(int(panel_)+1)%4)},
        {"Undo / redo","Ctrl Z / Y",SDL_Scancode(undo)},{"Save","Ctrl S",SDL_Scancode(save)},
        {"Feedback","F2",SDL_SCANCODE_F2},{"Leave","Esc",SDL_Scancode(leave)}};
    controls_.menu(canvas_,items);
}
}
