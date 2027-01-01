#include "lab/desktop/application.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace sim::lab {
namespace {
using namespace palette;
// A spectator view fills the window beneath the readouts. The front camera
// is evidence, so its raster is framed whole and nothing persistent covers it.
constexpr Rect window{0,0,Canvas::width,Canvas::height}, raster{16,16,1024,768};
constexpr Rect home_box{0,0,920,800}, options_box{0,0,864,800}, options_raster{16,16,832,768};
constexpr Rect column{1056,20,200,764}, map_box{column.x,584,column.w,200};
constexpr Rect pen{1208,20,48,40}; // drawn by Feedback
constexpr Rect tabs[] = {{880,90,188,48},{1068,90,188,48}};

Rect menu_row(int count, int i) {
    if (count == 4) return {944,300+i*68,312,60};
    int stride = 540/count;
    return {880,158+i*stride,376,stride-7};
}

Rect option_arrow(Rect row, int direction) {
    return {row.x+248+direction*86,row.y,42,row.h};
}

std::string clock_text(double seconds) {
    auto ticks = int64_t(std::floor(std::max(0.,seconds)*10+1e-6));
    std::ostringstream out;
    out << ticks/600 << ':' << std::setfill('0') << std::setw(2) << ticks/10%60 << '.' << ticks%10;
    return out.str();
}

// Name the side instead of the sign, which differs between interfaces.
std::string turned(double left, double unit, const char* suffix) {
    const auto value = std::lround(left*unit);
    return (value > 0 ? "L " : value < 0 ? "R " : "")+std::to_string(std::abs(value))+suffix;
}

// What one side of a comparison has that the other does not.
std::string difference(const FidelitySettings& own, const FidelitySettings& other) {
    std::string text;
    auto add = [&](bool changed, const std::string& name) {
        if (changed) text += (text.empty() ? "" : ", ")+name;
    };
    add(own.drive_model != other.drive_model,own.drive_model == "rc" ? "RC" : "Ideal");
    add(own.startup_lag_ms != other.startup_lag_ms,decimal_text(own.startup_lag_ms,0)+" ms");
    add(own.raised_floor != other.raised_floor,own.raised_floor ? "pad" : "no pad");
    add(own.object_motion != other.object_motion,own.object_motion ? "loose" : "fixed");
    add(own.floor_texture != other.floor_texture,own.floor_texture);
    return text;
}

// Camera IDs and option values in recordings and feedback retain their original spelling.
std::string label(std::string value) {
    for (size_t i=1;i<value.size();++i)
        value[i] = char(std::tolower(static_cast<unsigned char>(value[i])));
    return value;
}

std::string camera_label(View view) {
    return view == View::preview ? "Preview" : label(angles[int(view)]);
}

std::string option(const Options& o, int row) {
    switch (row) {
    case 8: return o.motor ? "RC car" : "Ideal";
    case 12: return std::to_string(rates[o.rate])+" Hz";
    case 16: return Rendering(o.rendering) == Rendering::picar_v1 ? "PiCar v1" : o.rendering ? "PiCar" : "Standard";
    case 17: return o.lens ? "PiCar 119" : "Map";
    default: return label(o.value(row));
    }
}

std::string scenario(const World& world) {
    auto id = world.configuration.document.at("scenarioId").get<std::string>();
    for (auto course : courses) if (id == course.file) return label(course.name);
    return "Custom";
}

void dot(Canvas& c, int x, int y, Color color, std::string_view text) {
    c.circle(x+5,y+8,4,color);
    c.text(x+20,y,text,13,light);
}

double body_scale(const World& w) { return w.configuration.vehicle.radius/body_radius; }

std::string zoom_label(double magnification) {
    return decimal_text(magnification,magnification < 1 ? 1 : 0)+"x";
}

// Every map layer, contact cue and clearance readout takes its shapes here.
// The last argument tells whether the shape is at the height of the car.
template<class Visit>
void footprints(const World& w, Visit&& visit) {
    const auto& map = *w.configuration.map;
    const auto band = body_band(w.pose,w.configuration.vehicle,map);
    for_each_solid(map,[&](const ObjectInstance&, const Solid& solid) {
        // Furniture above the car matters to a driver. A ceiling does not.
        if (solid.bottom < band.top+1) visit(solid.pose,solid.shape,intersects(solid,band));
    });
}

// Closest points on an obstacle and on the car, forward and left of its center.
struct Nearest {
    double gap = std::numeric_limits<double>::infinity();
    Vec at, from;
};

// True horizontal gap from the rounded chassis to a footprint or the room
// edge. Two separated rectangles are always closest at a corner of one.
Nearest nearest(const World& w) {
    const double scale = body_scale(w), corner = body_corner*scale;
    const Vec half{body_half_length*scale-corner,body_half_width*scale-corner};
    const Vec p = w.pose.position, d = w.pose.direction;
    std::array<Nearest,8> found;
    int count = 0;
    Nearest best;
    auto body = [&](Vec q) {
        const Vec r{q.x-p.x,q.z-p.z};
        return Vec{r.x*d.x+r.z*d.z,r.x*d.z-r.z*d.x};
    };
    auto consider = [&](Vec at, double radius = 0) {
        const Vec core{std::clamp(at.x,-half.x,half.x),std::clamp(at.z,-half.z,half.z)};
        const double distance = std::hypot(at.x-core.x,at.z-core.z);
        const Vec n = distance > 0 ? Vec{(at.x-core.x)/distance,(at.z-core.z)/distance} : Vec{};
        found[count++] = {std::max(0.,distance-radius-corner),{at.x-radius*n.x,at.z-radius*n.z},
                          {core.x+corner*n.x,core.z+corner*n.z}};
    };
    // A face meets two corners of the car almost at once. Report its middle.
    auto finish = [&] {
        const auto end = found.begin()+count;
        const auto first = std::min_element(found.begin(),end,[](const auto& a, const auto& b) { return a.gap < b.gap; });
        count = 0;
        if (first == end || first->gap >= best.gap) return;
        Nearest sum{first->gap,{},{}};
        int near = 0;
        for (auto i=found.begin();i!=end;++i) {
            if (i->gap > sum.gap+.02*scale) continue;
            sum.at = {sum.at.x+i->at.x,sum.at.z+i->at.z};
            sum.from = {sum.from.x+i->from.x,sum.from.z+i->from.z};
            ++near;
        }
        best = {sum.gap,{sum.at.x/near,sum.at.z/near},{sum.from.x/near,sum.from.z/near}};
    };
    const auto& map = *w.configuration.map;
    std::array<Vec,4> corners;
    for (int i=0;i<4;++i) {
        const double f = i<2 ? half.x : -half.x, l = i%2 ? half.z : -half.z;
        corners[i] = {p.x+f*d.x+l*d.z,p.z+f*d.z-l*d.x};
    }
    for (double edge : {-.5,.5}) {
        for (auto q : corners) consider(body({edge*map.columns,q.z}));
        finish();
        for (auto q : corners) consider(body({q.x,edge*map.rows}));
        finish();
    }
    footprints(w,[&](const Pose2& pose, const CollisionBox& shape, bool blocks) {
        if (!blocks) return;
        if (shape.circular) {
            consider(body(pose.position),shape.width/2);
            finish();
            return;
        }
        const double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
        auto place = [&](double x, double z) {
            const Vec q = rotate({x,z},c,s);
            consider(body({pose.position.x+q.x,pose.position.z+q.z}));
        };
        const double x = shape.width/2, z = shape.depth/2;
        for (int i=0;i<4;++i) {
            place(i<2 ? x : -x,i%2 ? z : -z);
            const Vec q = rotate({corners[i].x-pose.position.x,corners[i].z-pose.position.z},c,-s);
            place(std::clamp(q.x,-x,x),std::clamp(q.z,-z,z));
        }
        finish();
    });
    return best;
}

const char* contact_side(Vec at, double scale) {
    const bool left = at.z > .4*body_half_width*scale, right = at.z < -.4*body_half_width*scale;
    if (std::abs(at.x) < (body_half_length-body_corner)*scale)
        return at.z > 0 ? "Contact left side" : "Contact right side";
    if (at.x > 0) return left ? "Contact front left" : right ? "Contact front right" : "Contact ahead";
    return left ? "Contact rear left" : right ? "Contact rear right" : "Contact behind";
}
}

void Application::click(SDL_Point point, bool pressed) {
    if (pressed) {
        auto action = controls_.click(point);
        if (action != SDL_SCANCODE_UNKNOWN) {
            if (action == SDL_SCANCODE_F2) {
                if (feedback_.open(world().frame,"menu")) clear_controls();
            } else key(action);
            return;
        }
    }
    if (controls_.open) return;
    if (page_ == Page::run) return;
    bool home = page_ == Page::home;
    if (!home && pressed && SDL_PointInRect(&point,&tabs[!equipment_])) {
        key(SDL_SCANCODE_TAB);
        return;
    }
    const int count = home ? home_count : options_count();
    for (int i=0;i<count;++i) {
        auto row = menu_row(count,i);
        if (!SDL_PointInRect(&point,&row)) continue;
        if (selection_ != i) seed_digits_ = 0;
        selection_ = i;
        if (pressed) {
            const auto previous = option_arrow(row,-1);
            activate(!home && SDL_PointInRect(&point,&previous) ? -1 : 1);
        }
        break;
    }
}

// The only drawing of a rendered view. Fit a front camera image inside the
// area. A spectator image fills it and can lose its outer edge.
void Application::camera(Rect area) {
    if (visible_image()) {
        const auto [w,h] = frame_->size;
        const double x = double(area.w)/w, y = double(area.h)/h;
        const double scale = frame_->view == View::front ? std::min(x,y) : std::max(x,y);
        const int width = int(std::lround(scale*w)), height = int(std::lround(scale*h));
        canvas_.clip(&area);
        canvas_.image(image_.get(),{area.x+(area.w-width)/2,area.y+(area.h-height)/2,width,height});
        canvas_.clip(nullptr);
    } else canvas_.fill(area,panel);
    if (page_ == Page::run) controls_.bind(area,SDL_SCANCODE_C);
}

void Application::menu() {
    auto& c = canvas_;
    if (switching()) dot(c,950,32,gold,"Previous view");
    if (page_ == Page::home) {
        camera(home_box);
        c.text(960,150,option(options_,0),22,light);
        for (auto [x,mark,code] : {std::tuple{1176,"<",SDL_SCANCODE_LEFT},std::tuple{1216,">",SDL_SCANCODE_RIGHT}}) {
            Rect arrow{x,142,40,40};
            const bool hot = controls_.hovered(arrow);
            if (hot) c.fill(arrow,raised);
            c.center(arrow,mark,15,hot ? light : grey);
            controls_.bind(arrow,code);
        }
        c.text(960,200,"Seed "+option(options_,2)+"  /  "+(options_.motor ? "RC" : "Ideal"),14,grey);
        if (options_.record) dot(c,1172,200,coral,"Rec on");
        const char* labels[] = {"Free drive","Survey sprint","Options","Replay"};
        for (int i=0;i<home_count;++i) {
            auto row = menu_row(home_count,i);
            bool selected = selection_ == i;
            if (selected) {
                c.fill(row,raised);
                c.outline(row,controls_.hovered(row) ? grey : light);
            }
            c.text(row.x+16,row.y+20,labels[i],17,light);
            if (i == 1) c.right(1210,row.y+23,"45 s",13,grey);
            if (i == 3 && last_) c.right(1210,row.y+23,"Last run",13,grey);
            c.right(1239,row.y+23,">",13,selected ? light : grey);
        }
        if (selection_ == 3 && !last_) c.text(960,603,"Drop a saved JSON run here.",13,grey);
        return;
    }

    const bool sensor = shown_angle() == View::front;
    camera(sensor ? options_raster : options_box);
    if (sensor && !switching()) {
        const auto budget = options_.camera_budget();
        c.text(16,740,std::to_string(budget.image.width)+" x "+std::to_string(budget.image.height)+"    "+
               decimal_text(budget.requested_hz/budget.slots,1)+" Hz    "+
               (options_.device ? "Est. "+decimal_text(budget.latency_us()/1000.,1)+" ms" : "No device delay"),13,grey);
    }
    for (int i=0;i<2;++i) {
        auto tab = tabs[i];
        bool selected = i == int(equipment_);
        if (controls_.hovered(tab)) c.fill(tab,raised);
        c.center(tab,i ? "Car + video" : "Track",15,selected || controls_.hovered(tab) ? light : grey);
        c.fill({tab.x,tab.y+tab.h-2,tab.w,2},selected ? light : edge);
    }
    const char* track[] = {"Course","Floor","Seed","Raised pad","Start lag","View size","First view","Object motion"};
    const char* car[] = {"Drivetrain","Lighting","Rendering","Lens","RC camera","Device","Sample rate","JPEG quality","Record run"};
    for (int i=0;i<options_count();++i) {
        auto row = menu_row(options_count(),i);
        bool selected = selection_ == i;
        if (i == options_count()-1) {
            c.button(row,"Done",controls_.hovered(row),selected);
            continue;
        }
        if (selected) {
            c.fill(row,raised);
            c.outline(row,controls_.hovered(row) ? grey : light);
        }
        c.text(row.x+12,row.y+(row.h-15)/2,equipment_ ? car[i] : track[i],13,selected ? light : grey);
        for (int dir : {-1,1}) {
            auto arrow = option_arrow(row,dir);
            bool hot = controls_.hovered(arrow);
            if (hot) c.fill({arrow.x+3,arrow.y+(row.h-37)/2,36,37},edge);
            c.center(arrow,dir < 0 ? "<" : ">",13,selected ? light : grey);
        }
        c.center({row.x+204,row.y,130,row.h},option(options_,option_row(i)),13,light);
    }
    const char* track_help[] = {"","Changes appearance only","Type a number from 0 to 999",
        "Adds a driveable platform","From rest or reversal","Spectator views only","Starting camera",
        preview_.object_motion().objects.empty() ? "No loose items on this course" : "Loose items shift on impact",""};
    const char* lighting = options_.light == 1 ? "Fast removes lamps and shadows" :
                           options_.light == 2 ? (picar() ? "Dim limits exposure to 20 lux" : "Dim needs PiCar rendering") :
                           "Use the lights in the scene";
    const char* car_help[] = {"RC adds inertia and servo lag",lighting,
        Rendering(options_.rendering) == Rendering::picar_v1 ? "Original surfaces and lighting" :
            "PiCar adds rich surfaces and light","PiCar spans 119 degrees",
        "Front view and saved frames","Pi 4 timing is estimated","Requested capture rate",
        picar() ? "Front view and saved frames" : "Saved frames only","Front images and every input",""};
    c.text(892,739,equipment_ ? car_help[selection_] : track_help[selection_],13,grey);
}

void Application::show_controls() {
    auto& c = canvas_;
    // The editor occupies this corner while the rest of the view is frozen.
    if (feedback_.active()) return;
    const bool drive = page_ == Page::run, watch = drive && drive_->mode() == Mode::watch;
    // The pen's own caption opens over its neighbours.
    if (!controls_.hovered(pen)) {
        struct Tool { Canvas::Icon icon; const char* name; const char* key; SDL_Scancode action; };
        std::vector<Tool> tools;
        if (drive && !watch) {
            using Icon = Canvas::Icon;
            if (drive_->finished()) tools.push_back({Icon::restart,"Restart","R",SDL_SCANCODE_R});
            else tools.push_back({drive_->paused() ? Icon::play : Icon::pause,
                                  drive_->paused() ? "Resume" : "Pause","P",SDL_SCANCODE_P});
        }
        if (drive) tools.push_back({Canvas::Icon::camera,"Camera","C",SDL_SCANCODE_C});
        tools.push_back({Canvas::Icon::menu,"Controls","F1",SDL_SCANCODE_F1});
        int x = pen.x-51*int(tools.size())+1;
        for (const auto& tool : tools) {
            Rect box{x,pen.y,48,40};
            controls_.button(c,box,tool.icon,tool.action,tool.action == SDL_SCANCODE_F1 && controls_.open);
            if (controls_.hovered(box)) tip(box.y,tool.name,"",tool.key);
            x += 51;
        }
    }
    if (!controls_.open) return;
    std::vector<Controls::Item> items;
    if (!drive) {
        bool home = page_ == Page::home;
        items.push_back({"Select","W / S or arrows"});
        items.push_back({home ? "Open selection" : "Apply selection","Enter",SDL_SCANCODE_RETURN});
        if (home) {
            items.push_back({"Change course","A / D or arrows"});
            items.push_back({"Replay a file","Drop JSON"});
        } else {
            items.push_back({"Adjust","A / D or arrows"});
            items.push_back({"Switch panel","Tab",SDL_SCANCODE_TAB});
            if (!equipment_) items.push_back({"Enter seed","0 - 999"});
        }
        if (last_) items.push_back({"Save last run","K",SDL_SCANCODE_K});
        items.push_back({"Feedback","F2",SDL_SCANCODE_F2});
        items.push_back({home ? "Quit" : "Done","Esc",SDL_SCANCODE_ESCAPE});
    } else {
        bool replay = drive_->mode() == Mode::replay;
        if (!watch && !drive_->finished()) {
            if (!replay) {
                items.push_back({"Drive","WASD or arrows"});
                items.push_back({"Slow","Shift"});
                items.push_back({options_.motor ? "Coast" : "Stop","Space"});
            }
            items.push_back({drive_->paused() ? "Resume" : "Pause",replay ? "P or Space" : "P",SDL_SCANCODE_P});
            if (drive_->paused()) items.push_back({"Step",".",SDL_SCANCODE_PERIOD});
        }
        items.push_back({"Camera","C or 1-4",SDL_SCANCODE_C,label(angles[int(view_)])});
        items.push_back({"Map","M",SDL_SCANCODE_M,truth_ ? "Ground truth" : "Known floor"});
        items.push_back({"Map zoom","Z",SDL_SCANCODE_Z,zoom_label(map_magnification())});
        items.push_back({"Details","I",SDL_SCANCODE_I,details_ ? "On" : "Off"});
        items.push_back({"Rendering","G",SDL_SCANCODE_G,option(options_,16)});
        if (watch) items.push_back({"Camera size","V",SDL_SCANCODE_V,option(options_,10)});
        else {
            items.push_back({"Motion trace","T",SDL_SCANCODE_T,trace_ ? "On" : "Off"});
            if (replay) items.push_back({drive_->comparison() ? "Swap A / B" : "Compare","B",SDL_SCANCODE_B});
            if (recording_) items.push_back({"End recording","F",SDL_SCANCODE_F});
            items.push_back({replay ? "Save original" : "Save run","K",SDL_SCANCODE_K});
            items.push_back({"Replay","L",SDL_SCANCODE_L});
            items.push_back({"Restart","R",SDL_SCANCODE_R});
        }
        items.push_back({"Feedback","F2",SDL_SCANCODE_F2});
        items.push_back({watch ? "Close" : "Menu","Esc",SDL_SCANCODE_ESCAPE});
    }
    controls_.menu(c,items);
}

// Explain an icon or readout beside the column when the pointer asks.
void Application::tip(int y, std::string_view title, std::string_view detail, std::string_view key) {
    if (controls_.open || feedback_.active()) return;
    auto& c = canvas_;
    const int cap = std::max(24,c.measure(key,12)+12);
    const int w = std::max(c.measure(title,13),c.measure(detail,12))+cap+36, h = detail.empty() ? 40 : 56;
    const Rect box{column.x-8-w,y,w,h};
    c.fill(box,{ink.r,ink.g,ink.b,235});
    c.text(box.x+12,y+13,title,13,light);
    c.text(box.x+12,y+34,detail,12,grey);
    c.keycap(box.x+w-12-cap,y+(h-24)/2,key,light);
}

// The close-up keeps the chassis a constant size across vehicle scales.
// Keep the original zoom preset in feedback alongside the effective scale.
double Application::map_magnification() const {
    return zoom_ == 8 ? zoom_/body_scale(world()) : zoom_;
}

void Application::floor_plan(Rect box) {
    auto& c = canvas_;
    const auto& m = metrics();
    const auto& survey = m.survey;
    const auto& w = world();
    const bool close = truth_ && zoom_ == 8;
    const double magnify = map_magnification();
    const double pixels = magnify*box.w/(2*Survey::extent);
    const Vec focus = zoom_ > 1 ? w.pose.position : Vec{};
    auto place = [&](Vec p) {
        return SDL_FPoint{float(box.x+box.w/2+(p.x-focus.x)*pixels),float(box.y+box.h/2+(p.z-focus.z)*pixels)};
    };
    auto point = [&](Vec p) {
        auto q = place(p);
        return SDL_Point{int(std::lround(q.x)),int(std::lround(q.y))};
    };
    c.clip(&box);
    c.fill(box,{ink.r,ink.g,ink.b,228});
    if (!truth_) {
        if (!grid_) {
            grid_ = c.texture(Survey::side,Survey::side);
            SDL_SetTextureScaleMode(grid_.get(),SDL_ScaleModeNearest);
            SDL_SetTextureBlendMode(grid_.get(),SDL_BLENDMODE_BLEND);
        }
        // The display can run much faster than the survey. Avoid a synchronous
        // texture lock until the observed cells (or their scale) change.
        if (grid_epoch_ != w.epoch || grid_revision_ != survey.revision() || grid_zoom_ != zoom_) {
            void* data;
            int pitch;
            if (SDL_LockTexture(grid_.get(),nullptr,&data,&pitch) < 0)
                throw std::runtime_error(SDL_GetError());
            // A cell is smaller than a pixel in the overview. Widen returns there
            // so that a wall one cell thick survives the reduction.
            const auto& cells = survey.cells();
            const int spread = zoom_ == 1 ? 1 : 0;
            for (int y=0;y<Survey::side;++y) {
                auto row = reinterpret_cast<Color*>(static_cast<Uint8*>(data)+y*pitch);
                for (int x=0;x<Survey::side;++x) {
                    bool hit = false;
                    for (int j=std::max(0,y-spread);j<=y;++j)
                        for (int i=std::max(0,x-spread);i<=x;++i) hit |= cells[j*Survey::side+i] == Survey::Cell::hit;
                    row[x] = hit ? light : cells[y*Survey::side+x] == Survey::Cell::free ? Color{98,98,98,255} : Color{};
                }
            }
            SDL_UnlockTexture(grid_.get());
            grid_epoch_ = w.epoch;
            grid_revision_ = survey.revision();
            grid_zoom_ = zoom_;
        }
        auto corner = point({-Survey::extent,-Survey::extent});
        const int side = zoom_*box.w;
        c.image(grid_.get(),{corner.x,corner.y,side,side});
        // The present scan, from the left limit through its returns.
        const auto& fan = survey.fan();
        if (!fan.empty()) {
            const auto eye = place(survey.origin());
            c.stroke({place(fan.front().end),eye,place(fan.back().end)},1,{light.r,light.g,light.b,110});
        }
    } else {
        // Only this explicit layer reads the true room extents or footprints.
        const auto& map = *w.configuration.map;
        auto footprint = [&](Pose2 pose, double w, double h, Color color) {
            SDL_Point corners[4];
            for (int i=0;i<4;++i) {
                Vec p{(i==0 || i==3 ? -w : w)/2, (i<2 ? -h : h)/2};
                p = rotate(p,std::cos(pose.rotation),std::sin(pose.rotation));
                corners[i] = point({pose.position.x+p.x,pose.position.z+p.z});
            }
            c.triangle(corners[0],corners[1],corners[2],color);
            c.triangle(corners[2],corners[3],corners[0],color);
        };
        footprint({},map.columns,map.rows,{60,60,60,255});
        if (const auto& f = map.raised_floor) footprint(f->pose,2*f->half_extent,2*f->half_extent,{88,82,66,255});
        // Lay overhead shapes under the legs, posts and walls that block the car.
        for (bool solid : {false,true}) {
            footprints(w,[&](const Pose2& pose, const CollisionBox& shape, bool blocks) {
                if (blocks != solid) return;
                // At close zoom most of a furnished room is outside the map.
                const double reach = (shape.width+shape.depth)/2+box.w/(2*pixels);
                if (std::abs(pose.position.x-focus.x) > reach || std::abs(pose.position.z-focus.z) > reach) return;
                const Color color = solid ? grey : Color{88,88,88,255};
                if (shape.circular) {
                    auto p = point(pose.position);
                    c.circle(p.x,p.y,std::max(1,int(std::lround(shape.width*pixels/2))),color);
                } else footprint(pose,shape.width,shape.depth,color);
            });
        }
        if (close) {
            // The swept chassis, with two straight edges and rounded corners.
            const auto d = w.pose.direction;
            const Pose2 car{focus,-std::atan2(d.z,d.x)};
            const double scale = body_scale(w), r = body_corner*scale;
            const double length = body_half_length*scale, width = body_half_width*scale;
            footprint(car,2*length,2*(width-r),light);
            footprint(car,2*(length-r),2*width,light);
            for (double l : {r-length,length-r}) {
                for (double a : {r-width,width-r}) {
                    auto corner = rotate({l,a},d.x,-d.z);
                    auto p = point({focus.x+corner.x,focus.z+corner.z});
                    c.circle(p.x,p.y,int(std::lround(r*pixels)),light);
                }
            }
        }
    }
    auto trace = [&](const auto& trail, Color color) {
        std::vector<SDL_FPoint> path;
        for (auto p : trail) {
            const auto next = place(p);
            const bool step = path.size() < 2 || std::hypot(next.x-path.back().x,next.y-path.back().y) > 1.5f;
            if (step) path.push_back(next);
            else path.back() = next; // the end always reaches the car
        }
        c.stroke(path,1.5f,color);
    };
    if (truth_ && drive_->comparison()) {
        const auto& other = *drive_->comparison();
        trace(alternate_ ? drive_->metrics().trail : other.metrics.trail,light);
        auto ghost = point(alternate_ ? drive_->world().pose.position : other.world.pose.position);
        c.circle(ghost.x,ghost.y,4,light);
    }
    trace(m.trail,{mint.r,mint.g,mint.b,190});
    if (!close) {
        const auto center = place(w.pose.position);
        const Vec d = w.pose.direction;
        auto turn = [&](double x, double y) {
            return SDL_FPoint{center.x+float(x*d.x-y*d.z),center.y+float(x*d.z+y*d.x)};
        };
        const auto nose = turn(9,0), left = turn(-6,6), back = turn(-3,0), right = turn(-6,-6);
        c.stroke({nose,left,back,right,nose},4,ink);
        auto whole = [](SDL_FPoint p) { return SDL_Point{int(std::lround(p.x)),int(std::lround(p.y))}; };
        const Color color = m.in_contact ? coral : mint;
        c.triangle(whole(nose),whole(left),whole(back),color);
        c.triangle(whole(nose),whole(back),whole(right),color);
        c.stroke({nose,left,back,right,nose},1.2f,color);
    }
    const auto closest = close ? nearest(w) : Nearest{};
    if (close) {
        const Vec d = w.pose.direction;
        auto world_point = [&](Vec b) { return place({focus.x+b.x*d.x+b.z*d.z,focus.z+b.x*d.z-b.z*d.x}); };
        c.stroke({world_point(closest.from),world_point(closest.at)},2,m.in_contact ? coral : gold);
    }
    c.clip(nullptr);

    // Truth is opt-in and says so for as long as it stays on.
    c.outline(box,truth_ ? gold : controls_.hovered(box) ? grey : edge);
    if (truth_) {
        c.fill({box.x+1,box.y+1,c.measure("Truth",11)+13,21},ink);
        c.text(box.x+8,box.y+6,"Truth",11,gold);
    }
    controls_.bind(box,SDL_SCANCODE_M);
    const auto zoom = zoom_label(magnify);
    const int span = std::max(36,c.measure(zoom,11)+14);
    const Rect scale{box.x+box.w-span-1,box.y+1,span,24};
    c.fill(scale,controls_.hovered(scale) ? raised : Color{ink.r,ink.g,ink.b,150});
    c.right(scale.x+scale.w-7,scale.y+7,zoom,11,controls_.hovered(scale) ? light : grey);
    controls_.bind(scale,SDL_SCANCODE_Z);
    struct Ruler { double length; const char* label; };
    Ruler ruler{1,"1 U"};
    for (auto shorter : {Ruler{.25,"0.25 U"},Ruler{.05,"0.05 U"},Ruler{.01,"0.01 U"},Ruler{.001,"0.001 U"}})
        if (ruler.length*pixels > 60) ruler = shorter;
    const int bar = int(std::lround(ruler.length*pixels));
    const int x = box.x+box.w-9, y = box.y+box.h, reach = std::max(bar,c.measure(ruler.label,11))+6;
    c.fill({x-reach,y-31,reach+8,30},{ink.r,ink.g,ink.b,150});
    c.fill({x-bar,y-9,bar,2},light);
    c.right(x+2,y-26,ruler.label,11,light);
    if (close) {
        const auto gap = "Gap "+decimal_text(closest.gap,3);
        c.fill({box.x+1,y-23,c.measure(gap,11)+12,22},ink);
        c.text(box.x+8,y-17,gap,11,light);
    }
    if (controls_.hovered(scale)) tip(box.y,"Map zoom",truth_ && !close ? "Closest measures clearance" : "","Z");
    else if (controls_.hovered(box))
        tip(box.y,truth_ ? "Ground truth" : "Known floor",
            truth_ ? "Solids. Dim ones pass overhead" : "Ideal scan from the true pose","M");
}

void Application::history() {
    auto& c = canvas_;
    const auto& m = metrics();
    constexpr Rect box{16,632,1024,152};
    c.fill(box,panel);
    c.text(32,649,"Last 4 s",14,light);
    dot(c,32,685,light,"Command");
    dot(c,32,714,mint,"Travel");
    dot(c,32,743,coral,"Contact");
    constexpr int left = 228, right = 1024, mid = 708, span = 51;
    for (int i=-1;i<=1;++i) {
        int y = mid-span*i;
        c.right(left-12,y-6,std::to_string(100*i)+"%",11,grey);
        c.line(left,y,right,y,edge);
    }
    for (int i=0;i<=4;++i) {
        int x = right-i*(right-left)/4;
        c.line(x,mid-span,x,mid+span,edge);
    }
    // Join equal samples. Ticks narrower than a pixel would break into stripes
    // when the window scales the canvas down.
    const double now = world().simulation_time;
    auto at = [&](const TracePoint& p) {
        return float(right-(right-left)*std::min(1.,(now-p.seconds)/Metrics::history_seconds));
    };
    std::vector<SDL_FPoint> command, travel;
    auto extend = [&](std::vector<SDL_FPoint>& path, float from, float to, double value) {
        const float y = float(mid-span*value);
        if (path.empty() || path.back().y != y) path.push_back({from,y});
        else if (path.size() > 1 && path[path.size()-2].y == y) path.pop_back();
        path.push_back({to,y});
    };
    float touched = -1;
    for (size_t i=1;i<m.history.size();++i) {
        // The command and travel recorded at step b describe (a,b].
        const auto& b = m.history[i];
        const float from = at(m.history[i-1]), to = at(b);
        extend(command,from,to,b.command);
        extend(travel,from,to,b.speed);
        if (b.contact && touched < 0) touched = from;
        if (touched >= 0 && (!b.contact || i+1 == m.history.size())) {
            const int x = int(std::lround(touched)), end = int(std::lround(b.contact ? to : from));
            c.fill({x,mid-span,std::max(2,end-x),span*2+1},{coral.r,coral.g,coral.b,75});
            touched = -1;
        }
    }
    // A wider command line leaves both colors visible at equal speed.
    c.stroke(command,5,{150,150,150,255});
    c.stroke(travel,1.6f,mint);
}

// Rows are grouped by who could know them. Only the camera and the applied
// input are available to a vehicle. Gold marks the evaluator's own evidence.
void Application::telemetry(int bottom) {
    auto& c = canvas_;
    const auto& w = world();
    const auto& settings = w.configuration.fidelity;
    const auto& m = metrics();
    const auto f = w.fidelity_state();
    const bool watch = drive_->mode() == Mode::watch, sensor = shown_angle() == View::front;
    constexpr int left = column.x, right = column.x+column.w, middle = left+134;
    int y = 72;
    // Keep the pose and clearance visible alongside a sprint, comparison,
    // recording, pad or device budget. Compress spacing before dropping rows.
    const bool floor = settings.floor_texture != "map" || settings.raised_floor;
    const bool delay = sensor && options_.device && !switching();
    const bool props = !w.object_motion().objects.empty();
    const int rows = 18+floor+props+(settings.startup_lag_ms > 0)+settings.raised_floor+delay+
                     (watch && remote_rtt_us_);
    const int stride = std::clamp((bottom-y-24)/rows,14,20);
    auto row = [&](std::string_view name, const std::string& value, const std::string& asked = {}) {
        if (y+stride > bottom) return;
        c.text(left,y,name,12,grey);
        c.right(middle,y,asked,12,light);
        c.right(right,y,value,12,light);
        y += stride;
    };
    auto group = [&](std::string_view name, std::string_view value, Color color, std::string_view asked = {}) {
        y += 7;
        if (y+2*stride > bottom) return;
        c.fill({left,y-5,column.w,1},edge);
        c.circle(left+4,y+7,3,color);
        c.text(left+15,y,name,12,light);
        c.right(middle,y+1,asked,11,grey);
        c.right(right,y+1,value,11,grey);
        y += stride;
    };
    c.text(left,y,scenario(w),13,light);
    c.right(right,y+1,"Seed "+std::to_string(w.configuration.document.at("materials").at("seed").get<uint32_t>()),12,grey);
    y += stride+3;
    row("Model",settings.drive_model == "rc" ? "RC" : "Ideal");
    if (floor)
        row("Floor",settings.floor_texture+(settings.raised_floor ? " + pad" : ""));
    if (settings.startup_lag_ms > 0)
        row(f.lag_remaining_ms > 0 ? "Engaging" : "Start lag",
            decimal_text(f.lag_remaining_ms > 0 ? f.lag_remaining_ms : settings.startup_lag_ms,0)+" ms");
    row("Step",std::to_string(w.frame));
    if (watch) {
        row("Command",std::to_string(w.applied_command_sequence));
        if (remote_rtt_us_) row("Round trip",decimal_text(*remote_rtt_us_/1000.,1)+" ms");
    }

    const auto source = sensor ? front_source() : "Truth";
    group(camera_label(shown_angle()),switching() ? "Previous" : source,sensor && !switching() ? mint : gold);
    if (frame_) {
        const char* suffix = !current_image() ? " prior" : frame_->step < w.frame ? " held" : "";
        row("Image",std::to_string(frame_->step)+suffix);
        row("Pixels",std::to_string(frame_->size.width)+" x "+std::to_string(frame_->size.height));
    }
    if (sensor && picar() && !switching()) row("Rendering",option(options_,16));
    if (delay) row("Est. delay",decimal_text(options_.camera_budget().latency_us()/1000.,1)+" ms");

    // A remote host reports what it applied and not what was asked of it.
    group("Input %","applied",light,remote_rtt_us_ ? "" : "asked");
    const auto applied = w.applied_input();
    auto duty = [](const Input& input) {
        const auto value = std::lround(100*input.throttle*(int(input.forward)-int(input.reverse)));
        return (value > 0 ? "+" : "")+std::to_string(value);
    };
    auto steer = [](const Input& input) { return turned(input.steering,100,""); };
    row("Throttle",duty(applied),remote_rtt_us_ ? "" : duty(w.input));
    row("Steering",steer(applied),remote_rtt_us_ ? "" : steer(w.input));

    group("Ground truth","",gold);
    row("Clearance",decimal_text(nearest(w).gap,3)+" U");
    row("Contacts",std::to_string(m.contacts));
    if (props)
        row("Item shifts",settings.object_motion ? std::to_string(w.object_motion().revision) : "Fixed");
    const auto p = w.pose.position, d = w.pose.direction;
    row("X, Z",decimal_text(p.x,3)+", "+decimal_text(p.z,3));
    row("Heading",decimal_text(std::atan2(d.z,d.x),3)+" rad");
    const auto& spawn = w.configuration.document.at("spawn");
    const double heading = spawn.at("headingRadians").get<double>(), u = std::cos(heading), v = std::sin(heading);
    row("From start",decimal_text(std::hypot(p.x-spawn.at("x").get<double>(),p.z-spawn.at("z").get<double>()),2)+" U");
    row("Turned",turned(std::atan2(d.x*v-d.z*u,d.x*u+d.z*v),180/pi," deg"));
    if (settings.raised_floor)
        row("Lift, pitch",decimal_text(f.lift,3)+", "+decimal_text(f.pitch_up*180/pi,1));
    row("Floor seen",decimal_text(m.survey.free_area(),1)+" sq U");
    if (!watch) row("Travel",decimal_text(m.distance,1)+" U");
}

// Keep a contact visible across short neutral taps at rest. Once the car
// moves freely, even a fraction of a wheel width, the cue is obsolete.
Application::Contact Application::contact() {
    const auto& w = world();
    const auto& rows = metrics().history;
    Contact result;
    for (auto row = rows.rbegin();row != rows.rend();++row) {
        if (w.simulation_time-row->seconds > .5) break;
        if (row->contact) {
            const bool reverse = (row->speed != 0 ? row->speed : row->command) < 0;
            if (!result.active) {
                result = {true,reverse,false};
                touch_ = nearest(w).at;
            } else if (reverse != result.reverse) {
                result.wedged = true;
                break;
            }
        }
        if (row->speed != 0) break;
    }
    return result;
}

// Mark the touching side on the edge of the picture. The rear camera looks
// back over the car and the overhead view keeps north at the top.
void Application::contact_edge(Rect view) {
    const auto& w = world();
    const double scale = body_scale(w);
    double x = -touch_.z/(body_half_width*scale), y = -touch_.x/(body_half_length*scale);
    if (view_ == View::rear) { x = -x; y = -y; }
    if (view_ == View::overhead) {
        const auto d = w.pose.direction;
        x = touch_.x*d.x+touch_.z*d.z;
        y = touch_.x*d.z-touch_.z*d.x;
    }
    const double reach = std::max({std::abs(x),std::abs(y),1e-9});
    x /= reach;
    y /= reach;
    const int out = view_ == View::front ? 11 : 0; // stay outside the camera raster
    const bool level = std::abs(y) >= .95;
    Rect bar = level ? Rect{view.x+view.w/2+int(.3*x*view.w)-130,y < 0 ? view.y-out : view.y+view.h-6+out,260,6}
                     : Rect{x < 0 ? view.x-out : view.x+view.w-6+out,view.y+view.h/2+int(.3*y*view.h)-90,6,180};
    canvas_.fill(bar,coral);
}

// The buggy from above. Its front wheels follow the applied steering, a
// chevron shows requested drive and coral marks the side in contact.
void Application::posture(int x, int y, const Contact& contact) {
    auto& c = canvas_;
    const auto& w = world();
    const auto applied = w.applied_input();
    const float cx = x+.5f, cy = y+.5f;
    const Color rubber{214,214,214,255}, shell{128,128,128,255};
    auto wheel = [&](float dx, float dy, float half, float width, double turn) {
        const float u = half*float(std::sin(turn)), v = half*float(std::cos(turn));
        c.stroke({{cx+dx-u,cy+dy+v},{cx+dx+u,cy+dy-v}},width,rubber);
    };
    const double turn = -applied.steering*w.configuration.vehicle.max_steering_angle;
    c.stroke({{cx-9,cy-8},{cx+9,cy-8}},1.5f,shell);
    c.stroke({{cx-10,cy+8},{cx+10,cy+8}},1.5f,shell);
    c.stroke({{cx,cy-15},{cx,cy}},5,shell);
    c.stroke({{cx,cy-1},{cx,cy+12}},10,shell);
    c.stroke({{cx-9,cy+15},{cx+9,cy+15}},3,rubber);
    for (float track : {-10.f,10.f}) {
        wheel(track,-8,5,4,turn);
        wheel(1.05f*track,8,5.5f,5,0);
    }
    if (!remote_rtt_us_ && w.input.throttle > 0 && w.input.forward != w.input.reverse) {
        const float way = w.input.forward ? -1.f : 1.f, tip = cy+way*25;
        const Color color{light.r,light.g,light.b,Uint8(120+135*w.input.throttle)};
        c.stroke({{cx-7,tip-way*5},{cx,tip},{cx+7,tip-way*5}},2.4f,color);
    }
    if (contact.active) {
        const double scale = body_scale(w);
        const double l = std::clamp(-touch_.z/(body_half_width*scale),-1.,1.);
        const double a = std::clamp(-touch_.x/(body_half_length*scale),-1.,1.);
        c.circle(x+int(std::lround(12*l)),y+int(std::lround(16*a)),4,coral);
    }
}

// Build upward from the map. A plain drive needs one row. Modes that change
// what the player can do or measure add their own above it.
int Application::readouts(const Contact& contact) {
    auto& c = canvas_;
    const auto& drive = *drive_;
    const auto& w = world();
    int top = map_box.y;
    auto block = [&](int h, SDL_Scancode action = SDL_SCANCODE_UNKNOWN) {
        top -= h;
        Rect box{column.x,top,column.w,h};
        c.fill(box,veil);
        if (action != SDL_SCANCODE_UNKNOWN && controls_.hovered(box)) c.fill(box,raised);
        controls_.bind(box,action);
        return box;
    };
    auto progress = [&](Rect box, double fraction) {
        c.fill({box.x,box.y+box.h-3,box.w,3},edge);
        c.fill({box.x,box.y+box.h-3,int(std::lround(box.w*std::clamp(fraction,0.,1.))),3},light);
    };
    floor_plan(map_box);

    const bool watch = drive.mode() == Mode::watch, sprint = drive.mode() == Mode::sprint;
    const auto motion = block(64,watch ? SDL_SCANCODE_I : SDL_SCANCODE_T);
    if (controls_.hovered(motion))
        tip(motion.y,watch ? "Details" : "Motion trace",watch ? "" : "Command and travel over 4 s",watch ? "I" : "T");
    posture(motion.x+32,motion.y+32,contact);
    // A sprint has its own clock.
    const double travel = w.fidelity_state().applied_speed;
    const auto speed = decimal_text(std::abs(travel) < .005 ? 0 : travel,2);
    const int line = motion.y+(sprint ? 23 : 13);
    c.text(motion.x+68,line,speed,17,light);
    c.text(motion.x+74+c.measure(speed,17),line+5,"U/s",11,grey);
    if (!sprint) c.text(motion.x+68,motion.y+40,clock_text(w.simulation_time),12,grey);

    const double total = drive.mode() == Mode::replay ? drive.tape()->size()/w.configuration.fps : 0;
    if (drive.comparison()) {
        const auto& gap = drive.comparison()->gap;
        const auto row = block(44);
        if (!drive.finished() || drive.verified()) {
            // Small nudges can leave gaps of only a few thousandths of a map unit.
            auto distance = [&](int x, const char* label, double value) {
                c.center({x,row.y,100,19},label,11,grey);
                c.center({x,row.y+18,100,21},decimal_text(value,value < 1 ? 3 : 2)+" U",12,light);
            };
            distance(row.x,drive.finished() ? "RMS" : "Gap",drive.finished() ? gap.rms() : gap.current);
            distance(row.x+100,"Peak",gap.peak);
        }
        progress(row,total ? w.simulation_time/total : 1);
    }
    if (drive.comparison()) {
        const auto row = block(36,SDL_SCANCODE_B);
        for (int i=0;i<2;++i) {
            const Rect cell{row.x+36*i,row.y,36,row.h};
            const bool on = i == int(alternate_);
            if (on) c.fill(cell,raised);
            c.center(cell,i ? "B" : "A",14,on ? light : grey);
            if (on) c.fill({cell.x,cell.y+33,cell.w,3},light);
        }
        const auto& a = drive.world().configuration.fidelity;
        const auto& b = drive.comparison()->world.configuration.fidelity;
        c.fit(row.x+84,row.y+11,108,alternate_ ? difference(b,a) : difference(a,b),12,light);
        if (controls_.hovered(row)) tip(row.y,alternate_ ? "Back to the recording" : "Same inputs, new settings","","B");
    }
    if (recording_) {
        const auto row = block(36,SDL_SCANCODE_F);
        dot(c,row.x+8,row.y+10,coral,recording_->waiting() ? "Rec sync" : "Rec");
        c.right(row.x+192,row.y+11,"End",12,controls_.hovered(row) ? light : grey);
        if (controls_.hovered(row)) tip(row.y,"End recording","","F");
    } else if (exporting_) {
        const auto row = block(36);
        c.text(row.x+12,row.y+11,"Exporting episode",12,grey);
    }
    if (sprint) {
        const auto row = block(58);
        const double left = std::max(0.,Drive::sprint_seconds-w.simulation_time);
        c.text(row.x+12,row.y+9,"Time",11,grey);
        c.text(row.x+12,row.y+27,decimal_text(left,1),17,left < 10 && !drive.finished() ? gold : light);
        c.right(row.x+190,row.y+9,"Score",11,grey);
        c.right(row.x+190,row.y+27,decimal_text(drive.score(),1),17,light);
        progress(row,left/Drive::sprint_seconds);
    } else if (drive.mode() == Mode::replay && !drive.comparison()) {
        const auto row = block(38);
        c.text(row.x+12,row.y+10,"Replay",12,light);
        c.right(row.x+190,row.y+10,clock_text(total),12,grey);
        progress(row,total ? w.simulation_time/total : 1);
    } else if (watch) {
        const auto row = block(34);
        c.text(row.x+12,row.y+9,remote_rtt_us_ ? "Remote watch" : "Watching",12,light);
        c.circle(row.x+184,row.y+17,4,w.playing ? mint : grey);
    }
    return top;
}

Application::Prompt Application::prompt(const Contact& contact) const {
    const auto& drive = *drive_;
    const auto& w = world();
    const bool replay = drive.mode() == Mode::replay, watch = drive.mode() == Mode::watch;
    const Hint again{"R",replay ? "Again" : "Retry",SDL_SCANCODE_R}, replays{"L","Replay",SDL_SCANCODE_L};
    const Hint save{"K","Save",SDL_SCANCODE_K};
    if (drive.finished()) {
        if (replay) {
            const bool same = drive.verified();
            Prompt result{same ? drive.comparison() ? "A verified" : "Verified" : "Replay differs",{},same ? mint : coral,{again}};
            if (drive.comparison()) result.hints.push_back({"B","Swap",SDL_SCANCODE_B});
            return result;
        }
        const int hits = drive.metrics().contacts;
        if (drive.mode() == Mode::sprint)
            return {"Score "+decimal_text(drive.score(),1),std::to_string(hits)+(hits == 1 ? " contact" : " contacts"),light,
                    {again,replays,save}};
        return {"Tape full","",light,{save,replays,again}};
    }
    if (watch) {
        if (!w.playing) return {"Host paused","",light,{}};
        if (contact.active) return {contact_side(touch_,body_scale(w)),"",coral,{}};
        return {};
    }
    if (sprint_ready()) return {"Map the floor","45 s  /  contact -2",light,{{"W","Start",SDL_SCANCODE_P}}};
    if (drive.paused()) {
        const auto detail = queued_.empty() ? "Step "+std::to_string(w.frame) : std::to_string(queued_.size())+" queued";
        return {"Paused",detail,light,{{".","Next",SDL_SCANCODE_PERIOD},{"P","Resume",SDL_SCANCODE_P}}};
    }
    if (contact.active) {
        if (contact.wedged && !replay)
            return {"Blocked both ways","",coral,{{"A D","Steer"},{"R","Restart",SDL_SCANCODE_R}}};
        Prompt result{contact_side(touch_,body_scale(w)),drive.mode() == Mode::sprint ? "-2" : "",coral,{}};
        if (!replay) result.hints.push_back(contact.reverse ? Hint{"W","Pull forward"} : Hint{"S","Back out"});
        return result;
    }
    if (!driven_ && !replay)
        return {"","",light,{{"WASD","Drive"},{"C","Camera",SDL_SCANCODE_C},{"F1","Controls",SDL_SCANCODE_F1}}};
    return {};
}

// Below the car in a spectator view. The front camera's raster includes the
// floor ahead of its bumper, so use the free space beside or beneath it.
void Application::show_prompt(const Prompt& p, Rect view, int bottom) {
    if (p.title.empty() && p.hints.empty()) return;
    auto& c = canvas_;
    const bool sensor = shown_angle() == View::front;
    auto cap = [&](const Hint& hint) { return std::max(24,c.measure(hint.key,12)+12); };
    auto draw = [&](const Hint& hint, Rect box) {
        const bool hot = hint.action != SDL_SCANCODE_UNKNOWN && controls_.hovered(box);
        if (hot) c.fill(box,raised);
        const int w = c.keycap(box.x+8,box.y+(box.h-24)/2,hint.key,light);
        c.text(box.x+16+w,box.y+(box.h-15)/2,hint.label,13,hot || hint.action == SDL_SCANCODE_UNKNOWN ? light : grey);
        if (hint.action != SDL_SCANCODE_UNKNOWN) controls_.bind(box,hint.action);
    };
    if (sensor && (trace_ || !details_)) {
        const int h = 16+34*int(p.hints.size())+(p.title.empty() ? 0 : 24)+(p.detail.empty() ? 0 : 20);
        const Rect box{trace_ ? view.x+view.w+16 : column.x,(trace_ ? view.y+view.h : bottom-8)-h,column.w,h};
        c.fill(box,panel);
        if (!p.title.empty()) c.fill({box.x,box.y,3,box.h},p.tone);
        controls_.bind(box,SDL_SCANCODE_UNKNOWN);
        int y = box.y+12;
        if (!p.title.empty()) { c.text(box.x+14,y,p.title,13,light); y += 24; }
        if (!p.detail.empty()) { c.text(box.x+14,y,p.detail,12,grey); y += 20; }
        for (const auto& hint : p.hints) {
            draw(hint,{box.x+6,y-4,box.w-12,34});
            y += 34;
        }
        return;
    }
    constexpr int h = 44;
    int w = 12;
    if (!p.title.empty()) w += c.measure(p.title,14)+16;
    if (!p.detail.empty()) w += c.measure(p.detail,12)+16;
    for (const auto& hint : p.hints) w += cap(hint)+c.measure(hint.label,13)+28;
    const Rect box{view.x+(view.w-w)/2,sensor ? raster.y+raster.h-h : view.y+view.h-(trace_ ? 6 : 16)-h,w,h};
    c.fill(box,veil);
    if (!p.title.empty()) c.fill({box.x,box.y,3,h},p.tone);
    controls_.bind(box,SDL_SCANCODE_UNKNOWN);
    int x = box.x+16;
    if (!p.title.empty()) { c.text(x,box.y+14,p.title,14,light); x += c.measure(p.title,14)+16; }
    if (!p.detail.empty()) { c.text(x,box.y+15,p.detail,12,grey); x += c.measure(p.detail,12)+16; }
    if (p.title.empty()) x -= 8;
    for (const auto& hint : p.hints) {
        const int width = cap(hint)+c.measure(hint.label,13)+24;
        draw(hint,{x-8,box.y+4,width,h-8});
        x += width+4;
    }
}

const char* Application::front_source() const {
    if (picar()) return remote_rtt_us_ ? "Local JPEG" : "Camera JPEG";
    return remote_rtt_us_ ? "Local RGB" : "Camera RGB";
}

void Application::hud() {
    auto& c = canvas_;
    const bool sensor = shown_angle() == View::front, rows = trace_ || details_;
    // Open tools shrink the view. They never cover its subject.
    Rect view = sensor ? raster : window;
    if (trace_) view = sensor ? Rect{16,16,800,600} : Rect{0,0,1040,616};
    else if (details_) view = sensor ? Rect{16,16,1024,712} : Rect{0,0,1040,800};
    camera(view);
    if (trace_) history();

    const auto touching = contact();
    if (touching.active && !drive_->finished() && !switching()) contact_edge(view);
    const int top = readouts(touching);
    show_prompt(prompt(touching),view,top);
    if (rows) telemetry(top-8);
    else if (switching() || sensor || view_ == View::rear) {
        // Keep a prior view identifiable without painting over a front image.
        const std::string source = switching() ? "Previous / "+camera_label(shown_angle()) :
                                   sensor ? front_source() : "Rear view";
        const int w = c.measure(source,13)+32;
        if (!sensor) c.fill({column.x+column.w-w,68,w,30},veil);
        c.circle(column.x+column.w-w+13,83,4,sensor && !switching() ? mint : gold);
        c.right(column.x+column.w-6,75,source,13,light);
        if (sensor && !switching()) {
            c.right(column.x+column.w-6,99,option(options_,10),12,grey);
            if (picar()) c.right(column.x+column.w-6,121,option(options_,16),12,grey);
        }
    }
}

void Application::draw() {
    controls_.clear();
    auto& c = canvas_;
    c.clear(ink);
    if (remote_rtt_us_ && !drive_) {
        c.center(window,"Connecting",16,grey);
    } else {
        if (page_ == Page::run) hud();
        else menu();
        show_controls();
    }
    if (notice_seconds_ > 0 && !switching()) {
        const int middle = page_ == Page::home ? home_box.w/2 : page_ == Page::options ? options_box.w/2 :
                           view_ == View::front || trace_ || details_ ? raster.x+raster.w/2 : window.w/2;
        const int width = c.measure(notice_,14)+32;
        Rect box{middle-width/2,24,width,40};
        c.fill(box,veil);
        c.center(box,notice_,14,light);
    }
    feedback_.button(c);
    if (feedback_.active())
        feedback_.draw(c,world().frame,saves_,[this](const auto& dir) { return feedback_context(dir); });
    c.present();
}
}
