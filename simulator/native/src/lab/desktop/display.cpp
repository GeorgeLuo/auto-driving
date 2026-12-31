#include "lab/desktop/application.hpp"
#include <algorithm>
#include <cmath>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace sim::lab {
namespace {
using namespace palette;
constexpr Rect video_box{16,16,1024,768}, trace_box{16,16,800,600};
constexpr Rect home_box{16,64,896,672}, options_box{16,84,840,630};
constexpr Rect tabs[] = {{880,90,188,48},{1068,90,188,48}};

Rect menu_row(bool home, int i) {
    return home ? Rect{944,300+i*68,312,60} : Rect{880,158+i*65,376,57};
}

Rect option_arrow(Rect row, int direction) {
    return {row.x+248+direction*86,row.y,42,row.h};
}

std::string clock_text(double seconds) {
    auto ticks = int64_t(std::round(std::max(0.,seconds)*100));
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << ticks/6000 << ':'
        << std::setw(2) << ticks/100%60 << '.' << std::setw(2) << ticks%100;
    return out.str();
}

// Camera IDs and option values in recordings and feedback retain their original spelling.
std::string label(std::string value) {
    for (size_t i=1;i<value.size();++i)
        value[i] = char(std::tolower(static_cast<unsigned char>(value[i])));
    return value;
}

std::string option(const Options& o, int row) {
    switch (row) {
    case 8: return o.motor ? "RC car" : "Ideal";
    case 12: return std::to_string(rates[o.rate])+" Hz";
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

void source(Canvas& c, int x, int y, View view, bool local = false) {
    if (view == View::front) dot(c,x,y,mint,local ? "Local RGB" : "Camera RGB");
    else dot(c,x,y,gold,"Ground truth");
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
    for (int i=0;i<(home ? home_count : options_count);++i) {
        auto row = menu_row(home,i);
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

void Application::camera(Rect area) {
    if (visible_image()) {
        const int height = area.w*requested_height_/requested_width_;
        area.y += (area.h-height)/2;
        area.h = height;
        canvas_.image(image_.get(),area);
    } else {
        canvas_.fill(area,panel);
        canvas_.center(area,"Rendering...",14,grey);
    }
    if (page_ == Page::run) {
        controls_.bind(area,SDL_SCANCODE_C);
        if (controls_.hovered(area) && !controls_.open) canvas_.outline(area,grey);
    }
}

void Application::menu() {
    auto& c = canvas_;
    if (page_ == Page::home) {
        camera(home_box);
        source(c,home_box.x,32,angle());
        c.text(944,169,option(options_,0),25,light);
        c.text(944,222,"Seed "+option(options_,2)+"  /  "+(options_.motor ? "RC" : "Ideal"),14,grey);
        if (options_.record) dot(c,1164,222,coral,"Rec on");
        const char* labels[] = {"Free drive","Survey sprint","Options","Replay"};
        for (int i=0;i<home_count;++i) {
            auto row = menu_row(true,i);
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
        if (selection_ == 1) {
            c.text(960,603,"Map free floor.",14,grey);
            c.text(960,632,"Lose 2 points per contact.",13,grey);
        } else if (selection_ == 3 && !last_) {
            c.text(960,603,"Drop a saved JSON run here.",13,grey);
        }
        return;
    }

    camera(options_box);
    source(c,options_box.x,32,angle());
    if (equipment_) {
        const auto budget = options_.camera_budget();
        c.right(856,32,decimal_text(budget.requested_hz/budget.slots,1)+" Hz   /   "+
                (options_.device ? "Est. "+decimal_text(budget.latency_us()/1000.,1)+" ms" : "No device delay"),
                13,grey);
    }
    for (int i=0;i<2;++i) {
        auto tab = tabs[i];
        bool selected = i == int(equipment_);
        if (controls_.hovered(tab)) c.fill(tab,raised);
        c.center(tab,i ? "Car + video" : "Track",15,selected || controls_.hovered(tab) ? light : grey);
        c.fill({tab.x,tab.y+tab.h-2,tab.w,2},selected ? light : edge);
    }
    const char* track[] = {"Course","Floor","Seed","Raised pad","Start lag","View size","First view"};
    const char* car[] = {"Drivetrain","Lighting","RC camera","Device","Sample rate","JPEG quality","Record run"};
    for (int i=0;i<options_count;++i) {
        auto row = menu_row(false,i);
        bool selected = selection_ == i;
        if (i == options_count-1) {
            c.button(row,"Done",controls_.hovered(row),selected);
            continue;
        }
        if (selected) {
            c.fill(row,raised);
            c.outline(row,controls_.hovered(row) ? grey : light);
        }
        c.text(row.x+12,row.y+21,equipment_ ? car[i] : track[i],13,selected ? light : grey);
        for (int dir : {-1,1}) {
            auto arrow = option_arrow(row,dir);
            bool hot = controls_.hovered(arrow);
            if (hot) c.fill({arrow.x+3,arrow.y+10,36,37},edge);
            c.center(arrow,dir < 0 ? "<" : ">",13,selected ? light : grey);
        }
        c.center({row.x+204,row.y,130,row.h},option(options_,i+(equipment_ ? 8 : 0)),13,light);
    }
    const char* track_help[] = {"","Changes appearance only","Type a number from 0 to 999",
        "Adds a driveable platform","From rest or reversal","Spectator views only","Starting camera",""};
    const char* car_help[] = {"RC adds inertia and servo lag","Fast removes lamps and shadows",
        "Front view and saved frames","Pi 4 timing is estimated","Requested capture rate",
        "Saved frames only","Front images and every input",""};
    c.text(892,739,equipment_ ? car_help[selection_] : track_help[selection_],13,grey);
}

void Application::show_controls() {
    auto& c = canvas_;
    // The editor occupies this corner while the rest of the view is frozen.
    if (!feedback_.active()) controls_.launcher(c);
    if (!controls_.open) return;
    std::vector<Controls::Item> items;
    if (!drive_) {
        bool home = page_ == Page::home;
        items.push_back({"Select","W / S or arrows"});
        items.push_back({home ? "Open selection" : "Apply selection","Enter",SDL_SCANCODE_RETURN});
        if (home) items.push_back({"Replay a file","Drop JSON"});
        else {
            items.push_back({"Adjust","A / D or arrows"});
            items.push_back({"Switch panel","Tab",SDL_SCANCODE_TAB});
            if (!equipment_) items.push_back({"Enter seed","0 - 999"});
        }
        if (last_) items.push_back({"Save last run","K",SDL_SCANCODE_K});
        items.push_back({home ? "Quit" : "Done","Esc",SDL_SCANCODE_ESCAPE});
    } else {
        bool watch = drive_->mode() == Mode::watch;
        bool replay = drive_->mode() == Mode::replay;
        if (!watch && !drive_->finished()) {
            if (!replay) {
                items.push_back({"Drive","WASD or arrows"});
                items.push_back({"Precision","Shift"});
                items.push_back({options_.motor ? "Coast" : "Stop","Space"});
            }
            items.push_back({drive_->paused() ? "Resume" : "Pause","P",SDL_SCANCODE_P});
            if (drive_->paused()) items.push_back({"Step",".",SDL_SCANCODE_PERIOD});
        }
        items.push_back({"Camera","C / Tab / 1-4",SDL_SCANCODE_C});
        items.push_back({"Map layer","M",SDL_SCANCODE_M});
        items.push_back({"Map zoom","Z",SDL_SCANCODE_Z});
        if (watch) {
            items.push_back({"Resolution","V",SDL_SCANCODE_V});
            items.push_back({"Details","I",SDL_SCANCODE_I});
        } else {
            items.push_back({"Motion trace","T",SDL_SCANCODE_T});
            if (replay) items.push_back({drive_->comparison() ? "Swap A / B" : "Compare","B",SDL_SCANCODE_B});
            if (recording_) items.push_back({"End recording","F",SDL_SCANCODE_F});
            items.push_back({replay ? "Save original" : "Save run","K",SDL_SCANCODE_K});
            items.push_back({"Replay","L",SDL_SCANCODE_L});
            items.push_back({"Restart","R",SDL_SCANCODE_R});
        }
        items.push_back({watch ? "Close" : "Home","Esc",SDL_SCANCODE_ESCAPE});
    }
    items.push_back({"Feedback","F2",SDL_SCANCODE_F2});
    controls_.menu(c,items,page_ == Page::home);
}

std::optional<double> Application::floor_plan(Rect box) {
    std::optional<double> gap;
    auto& c = canvas_;
    const auto& m = metrics();
    const auto& survey = m.survey;
    const auto& w = world();
    int side = zoom_*box.w;
    double pixels = side / (2*Survey::extent);
    Vec focus = zoom_ > 1 ? w.pose.position : Vec{};
    const bool close = truth_ && zoom_ == 8;
    auto point = [&](Vec p) {
        return SDL_Point{box.x+box.w/2+int(std::round((p.x-focus.x)*pixels)),
                         box.y+box.h/2+int(std::round((p.z-focus.z)*pixels))};
    };
    auto path = [&](Vec a, Vec b, Color color) {
        auto p = point(a), q = point(b);
        c.line(p.x,p.y,q.x,q.y,color);
    };
    c.clip(&box);
    c.fill(box,panel);
    if (!truth_) {
        if (!grid_) {
            grid_ = c.texture(Survey::side,Survey::side);
            SDL_SetTextureScaleMode(grid_.get(),SDL_ScaleModeNearest);
        }
        void* data;
        int pitch;
        if (SDL_LockTexture(grid_.get(),nullptr,&data,&pitch) < 0)
            throw std::runtime_error(SDL_GetError());
        for (int y=0;y<Survey::side;++y) {
            auto row = reinterpret_cast<Color*>(static_cast<Uint8*>(data)+y*pitch);
            for (int x=0;x<Survey::side;++x) {
                auto sample = survey.cells()[y*Survey::side+x];
                row[x] = sample == Survey::Cell::hit ? gold :
                         sample == Survey::Cell::free ? Color{99,99,99,255} : panel;
            }
        }
        SDL_UnlockTexture(grid_.get());
        auto corner = point({-Survey::extent,-Survey::extent});
        c.image(grid_.get(),{corner.x,corner.y,side,side});
        const auto& fan = survey.fan();
        for (size_t i=0;i<fan.size();++i) {
            if (i == 0 || i+1 == fan.size()) path(survey.origin(),fan[i].end,{237,237,237,150});
            if (fan[i].hit) {
                auto p = point(fan[i].end);
                c.fill({p.x-1,p.y-1,3,3},gold);
            }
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
        if (const auto& f = map.raised_floor) footprint(f->pose,2*f->half_extent,2*f->half_extent,{146,122,66,255});
        for (const auto& object : map.objects) {
            const auto& b = object.asset->collision;
            if (!b) continue;
            if (b->circular) {
                auto p = point(object.pose.position);
                int radius = int(std::round(b->width*pixels/2));
                // At a corner the bounding box can enter the view before
                // the post itself. Only measure a foot with visible pixels.
                double dx = p.x-std::clamp(p.x,box.x,box.x+box.w-1);
                double dy = p.y-std::clamp(p.y,box.y,box.y+box.h-1);
                if (dx*dx+dy*dy > double(radius)*radius) continue;
                c.circle(p.x,p.y,radius,grey);
                if (close) {
                    double d = circle_clearance(w.pose,w.configuration.vehicle.radius,object.pose.position,b->width);
                    if (!gap || d < *gap) gap = std::max(0.,d);
                }
            } else footprint(object.pose,b->width,b->depth,grey);
        }
        if (close) {
            // The same two straight edges and four rounded corners used in
            // the post sweep. Leave box and perimeter margins out of this layer.
            auto d = w.pose.direction;
            Pose2 car{focus,-std::atan2(d.z,d.x)};
            double scale = w.configuration.vehicle.radius/body_radius;
            double length = body_half_length*scale, width = body_half_width*scale;
            double r = body_corner*scale;
            footprint(car,2*length,2*(width-r),light);
            footprint(car,2*(length-r),2*width,light);
            for (double l : {r-length,length-r}) {
                for (double a : {r-width,width-r}) {
                    auto corner = rotate({l,a},d.x,-d.z);
                    auto p = point({focus.x+corner.x,focus.z+corner.z});
                    c.circle(p.x,p.y,int(std::round(r*pixels)),light);
                }
            }
        }
    }
    for (int i=-6;i<=6;i+=2) {
        double k = i;
        Color line{255,255,255,22};
        path({-6,k},{6,k},line);
        path({k,-6},{k,6},line);
    }
    auto trace = [&](const auto& trail, Color color) {
        for (size_t i=1;i<trail.size();++i) path(trail[i-1],trail[i],color);
    };
    if (truth_ && drive_->comparison()) {
        const auto& other = *drive_->comparison();
        trace(alternate_ ? drive_->metrics().trail : other.metrics.trail,gold);
        auto ghost = point(alternate_ ? drive_->world().pose.position : other.world.pose.position);
        c.circle(ghost.x,ghost.y,5,gold);
    }
    trace(m.trail,light);
    auto pose = w.pose;
    auto center = point(pose.position);
    auto arrow = [&](int x, int y) {
        Vec d = pose.direction;
        return SDL_Point{center.x+int(std::round(x*d.x-y*d.z)),center.y+int(std::round(x*d.z+y*d.x))};
    };
    c.circle(center.x,center.y,8,ink);
    c.triangle(arrow(10,0),arrow(-5,5),arrow(-5,-5),m.in_contact ? coral : mint);
    c.clip(nullptr);
    c.outline(box,controls_.hovered(box) ? grey : edge);
    c.fill({box.x+4,box.y+4,20,20},{10,10,10,190});
    c.text(box.x+9,box.y+8,"N",11,light);
    const int bar = int(std::round(pixels*(close ? .25 : 1.)));
    int x = box.x+box.w-10, y = box.y+box.h;
    c.right(x,y-22,close ? "0.25 U" : "1 U",11,light);
    c.fill({x-bar,y-28,bar,2},light);
    controls_.bind(box,SDL_SCANCODE_M);
    return gap;
}

void Application::history() {
    auto& c = canvas_;
    const auto& m = metrics();
    c.fill({16,632,1024,152},panel);
    c.text(32,649,"Last 4 s",14,light);
    dot(c,32,685,gold,"Command");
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
    auto point = [&](const TracePoint& p, double value) {
        double age = world().simulation_time - p.seconds;
        return SDL_Point{right-int(std::round((right-left)*age/Metrics::history_seconds)),
                         mid-int(std::round(span*value))};
    };
    for (size_t i=1;i<m.history.size();++i) {
        const auto& a = m.history[i-1];
        const auto& b = m.history[i];
        SDL_Point from = point(a,a.command), to = point(b,b.command);
        if (b.contact) c.fill({from.x,mid-span,std::max(1,to.x-from.x),span*2+1},{239,107,107,75});
        // The command and travel recorded at step b describe (a,b].
        // A wider command line leaves both colors visible at equal speed.
        c.fill({from.x,to.y-1,std::max(1,to.x-from.x),3},gold);
        c.line(from.x,from.y,from.x,to.y,gold);
        from = point(a,a.speed);
        to = point(b,b.speed);
        c.line(from.x,to.y,to.x,to.y,mint);
        c.line(from.x,from.y,from.x,to.y,mint);
    }
}

void Application::telemetry() {
    auto& c = canvas_;
    const auto& w = world();
    const auto& settings = w.configuration.fidelity;
    const auto& m = metrics();
    auto f = w.fidelity_state();
    int y = 28;
    c.text(840,y,scenario(w),16,light);
    y += 40;
    auto row = [&](std::string_view name, const std::string& value) {
        c.text(840,y,name,12,grey);
        c.right(1032,y,value,12,light);
        y += 32;
    };
    auto divider = [&] {
        c.line(840,y+3,1032,y+3,edge);
        y += 24;
    };
    row("Seed",std::to_string(w.configuration.document.at("materials").at("seed").get<uint32_t>()));
    row("Floor",settings.floor_texture+(settings.raised_floor ? " + pad" : ""));
    row("Drive",settings.drive_model == "rc" ? "RC" : "Ideal");
    row("Start lag",decimal_text(settings.startup_lag_ms,0)+" ms");
    divider();
    row("Step",std::to_string(w.frame));
    if (visible_image()) row(current_image() && frame_->step < w.frame ? "Held image" : "Image",
                             std::to_string(frame_->step));
    row("Clock",decimal_text(w.configuration.fps,0)+" Hz");
    row("Pixels",std::to_string(requested_width_)+" x "+std::to_string(requested_height_));
    if (view_ == View::front && options_.device) row("Device",option(options_,11)+" est.");
    divider();
    row("Lift",decimal_text(f.lift,3)+" U");
    row("Pitch",decimal_text(f.pitch_up*180/pi,1)+" deg");
    row("Free area",decimal_text(m.survey.free_area(),1)+" sq U");
    if (drive_->mode() == Mode::watch) {
        if (remote_rtt_us_) row("RTT",decimal_text(*remote_rtt_us_/1000.,1)+" ms");
    } else {
        if (drive_->mode() != Mode::drive) row("Travel",decimal_text(m.distance,1)+" U");
        row("Contacts",std::to_string(m.contacts));
        if (drive_->comparison()) {
            row("Speed",decimal_text(f.applied_speed,2)+" U/s");
            row("Steering",decimal_text(w.applied_input().steering*100,0)+"%");
        }
    }
}

void Application::comparison_bar() {
    auto& c = canvas_;
    const auto& gap = drive_->comparison()->gap;
    controls_.button(c,{1056,592,200,40},alternate_ ? "B    Options    >" : "A    Recorded    >",SDL_SCANCODE_B);
    if (drive_->finished() && !drive_->verified()) return;
    auto row = [&](int y, const char* name, double value) {
        c.text(1056,y,name,13,grey);
        c.right(1256,y,decimal_text(value,3)+" U",13,light);
    };
    row(648,"Gap",gap.current);
    row(676,"Peak",gap.peak);
    if (drive_->finished()) row(704,"RMS",gap.rms());
}

void Application::hud() {
    auto& c = canvas_;
    const auto& drive = *drive_;
    const auto& w = world();
    const auto& m = metrics();
    auto f = w.fidelity_state();
    bool watch = drive.mode() == Mode::watch, replay = drive.mode() == Mode::replay;
    bool sprint = drive.mode() == Mode::sprint;
    bool paused = drive.paused(), finished = drive.finished();

    if (trace_) {
        camera(trace_box);
        history();
    } else if (watch_details_) {
        camera({16,100,800,600});
    } else camera(video_box);
    if (trace_ || watch_details_) telemetry();

    const char* modes[] = {"Free drive","Survey sprint","Replay","Watch"};
    c.text(1056,84,remote_rtt_us_ ? "Remote watch" : modes[int(drive.mode())],16,light);
    double time = sprint ? Drive::sprint_seconds - w.simulation_time : w.simulation_time;
    c.text(1056,124,clock_text(time),17,sprint && time < 10 ? gold : light);
    if (!watch) {
        Rect play = finished ? Rect{1184,112,72,44} : Rect{1208,112,48,44};
        controls_.button(c,play,finished ? "Retry" : "",finished ? SDL_SCANCODE_R : SDL_SCANCODE_P);
        if (!finished) {
            if (paused) c.triangle({1226,125},{1226,143},{1240,134},light);
            else {
                c.fill({1226,127,4,14},light);
                c.fill({1234,127,4,14},light);
            }
        }
    }
    if (finished) {
        if (replay) dot(c,1056,173,drive.verified() ? mint : coral,drive.verified() ?
                        (drive.comparison() ? "A verified" : "Verified") : "Replay differs");
        else dot(c,1056,173,gold,sprint ? "Finished" : "Tape full");
    } else {
        dot(c,1056,173,paused ? gold : mint,paused ? "Paused" : "Live");
        if (watch) c.right(1256,173,"Read only",13,light);
        else if (recording_) {
            Rect rec{1144,161,112,40};
            if (controls_.hovered(rec)) c.fill(rec,raised);
            dot(c,1152,173,coral,controls_.hovered(rec) ? "End rec" : recording_->waiting() ? "Rec sync" : "Rec");
            controls_.bind(rec,SDL_SCANCODE_F);
        } else if (exporting_) c.right(1256,173,"Exporting",13,grey);
    }

    const Rect selector{1056,212,200,70};
    controls_.button(c,selector,"",SDL_SCANCODE_C);
    c.text(1068,224,label(angles[int(view_)]),14,light);
    if (view_ == View::front) c.right(1228,226,option(options_,10),11,grey);
    source(c,1068,252,view_,bool(remote_rtt_us_));
    c.right(1243,239,">",13,grey);

    auto gap = floor_plan({1056,298,200,200});
    controls_.button(c,{1056,498,148,40},truth_ ? "Ground truth" : "Known floor",SDL_SCANCODE_M);
    if (truth_) c.fill({1056,498,3,40},gold);
    controls_.button(c,{1204,498,52,40},std::to_string(zoom_)+"x",SDL_SCANCODE_Z);

    if (m.in_contact) dot(c,1056,558,coral,"Contact");
    else if (f.lag_remaining_ms > 0)
        dot(c,1056,558,gold,"Engaging "+decimal_text(f.lag_remaining_ms,0)+" ms");
    else if (!queued_.empty())
        dot(c,1056,558,gold,"Queued "+std::to_string(queued_.size()));
    else if (gap) {
        c.text(1056,558,"Circle gap",12,grey);
        c.right(1256,558,decimal_text(*gap,3)+" U",12,light);
    } else c.text(1056,558,truth_ ? "Collision shapes" : "Scan + true pose",12,grey);

    if (drive.comparison()) comparison_bar();
    else {
        const auto speed = decimal_text(f.applied_speed,2);
        int size = speed.size() <= 5 ? 19 : 13;
        c.text(1056,616-size,speed,size,light);
        c.text(1064+c.measure(speed,size),604,"U/s",12,grey);
        c.right(1256,604,w.input.forward ? "Fwd" : w.input.reverse ? "Rev" : "Idle",12,light);
        bool servo = w.configuration.fidelity.drive_model == "rc";
        c.fill({1056,647,200,3},edge);
        int steering = int(-98*w.applied_input().steering);
        c.fill({1156+std::min(0,steering),647,std::abs(steering),3},grey);
        c.fill({1155+steering,641,3,14},light);
        if (servo && !remote_rtt_us_)
            c.fill({1154-int(98*w.input.steering),636,5,3},gold);
        c.text(1056,663,"L",11,grey);
        c.center({1056,655,200,29},servo ? "RC servo" : "Steering",11,grey);
        c.right(1256,663,"R",11,grey);
        if (sprint) {
            c.text(1056,705,"Score",14,grey);
            c.right(1256,703,decimal_text(drive.score(),1),16,light);
        } else if (watch) {
            c.text(1056,705,"Command",13,grey);
            c.right(1256,705,std::to_string(w.applied_command_sequence),13,light);
        } else if (trace_) {
            c.text(1056,705,replay ? "Total steps" : "Travel",13,grey);
            c.right(1256,705,replay ? std::to_string(drive.tape()->size()) : decimal_text(m.distance,1)+" U",13,light);
        } else {
            c.text(1056,705,"Step",13,grey);
            c.right(1256,705,std::to_string(w.frame),13,light);
        }
    }
    if (watch) controls_.button(c,{1056,740,200,44},watch_details_ ? "Hide details" : "Details",SDL_SCANCODE_I,watch_details_);
    else {
        controls_.bind({1056,588,200,140},SDL_SCANCODE_T);
        controls_.button(c,{1056,740,200,44},trace_ ? "Hide trace" : "Motion trace",SDL_SCANCODE_T,trace_);
    }
}

void Application::draw() {
    controls_.clear();
    auto& c = canvas_;
    c.clear(ink);
    if (remote_rtt_us_ && !drive_) {
        c.center(video_box,"Connecting...",16,grey);
    } else {
        if (page_ == Page::run) hud();
        else menu();
        show_controls();
    }
    if (notice_seconds_ > 0) {
        const int width = c.measure(notice_,14)+40;
        Rect box{464-width/2,40,width,52};
        c.fill(box,panel);
        c.outline(box,grey);
        c.center(box,notice_,14,light);
    }
    feedback_.button(c);
    if (feedback_.active())
        feedback_.draw(c,world().frame,saves_,[this](const auto& dir) { return feedback_context(dir); });
    c.present();
}
}
