#include "lab/desktop/application.hpp"
#include <algorithm>
#include <cmath>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace sim::lab {
namespace {
constexpr Color ink{11,19,28,255}, panel{20,32,44,255}, raised{33,49,63,255};
constexpr Color light{237,244,246,255}, grey{162,184,198,255}, edge{53,74,88,255};
constexpr Color mint{75,238,199,255}, gold{255,198,80,255}, coral{255,112,90,255};
constexpr Color shade{8,16,24,224};

std::string number(double value, int digits = 2) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(digits) << value;
    return out.str();
}

std::string clock_text(double seconds) {
    auto ticks = int64_t(std::round(std::max(0.,seconds)*100));
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << ticks/6000 << ':'
        << std::setw(2) << ticks/100%60 << '.' << std::setw(2) << ticks%100;
    return out.str();
}

std::string scenario(const World& world) {
    auto id = world.configuration.document.at("scenarioId").get<std::string>();
    for (auto course : courses) if (id == course.file) return course.name;
    return "CUSTOM";
}

void mark(Canvas& c, int x, int y) {
    for (int i=0;i<2;++i) {
        int u = x + 14*i;
        Color color = i == 0 ? mint : gold;
        c.triangle({u,y+22},{u+10,y},{u+19,y},color);
        c.triangle({u,y+22},{u+19,y},{u+9,y+22},color);
    }
}

void badge(Canvas& c, int x, int y, std::string_view label, Color color) {
    c.fill({x,y,c.measure(label,12,1)+26,31},shade);
    c.fill({x,y,3,31},color);
    c.text(x+13,y+9,label,12,color,1);
}

void guide(Canvas& c, int x, int y, std::string_view key, std::string_view message) {
    c.text(x,y,key,14,mint);
    c.text(x+104,y,message,14,light);
}

constexpr Rect preview_box{536,100,704,528}, video_box{24,64,896,672};
}

void Application::hint(int x, std::string_view key, std::string_view label, SDL_Scancode action) {
    auto& c = canvas_;
    int w = c.measure(key,12)+18;
    c.fill({x,754,w,29},raised);
    c.text(x+9,762,key,12,light);
    c.text(x+w+9,762,label,12,grey);
    if (action != SDL_SCANCODE_UNKNOWN)
        shortcuts_.push_back({{x,750,w+9+c.measure(label,12),36},action});
}

void Application::camera() {
    Rect area = page_ == Page::run ? video_box : preview_box;
    if (frame_ && frame_->matches(world(),angle()) && frame_->size.width == requested_width_)
        canvas_.image(image_.get(),area);
    else {
        canvas_.fill(area,panel);
        canvas_.text(area.x+28,area.y+area.h/2,"FOCUSING...",15,grey,1);
    }
}

void Application::menu() {
    auto& c = canvas_;
    bool home = page_ == Page::home;
    mark(c,48,36);
    c.text(96,39,"AUTOMA",15,light,3);
    c.text(224,39,"/  NATIVE SIMULATOR",15,grey,1);
    c.right(1240,40,"CHASE    /    DRIVE LAB",13,grey,2);
    c.line(48,79,1240,79,edge);

    if (home) {
        c.text(48,118,"CHASE",68,light,3);
        c.text(51,218,"DRIVE LAB",25,mint,7);
        const char* labels[] = {"FREE DRIVE","SURVEY SPRINT","OPTIONS","REPLAY"};
        for (int i=0;i<4;++i) {
            int y = 300+78*i;
            bool active = selection_ == i;
            Color fg = active ? ink : light;
            c.fill({48,y,446,70},active ? mint : panel);
            c.text(72,y+27,"0"+std::to_string(i+1),14,active ? ink : grey,1);
            c.text(127,y+24,labels[i],19,fg,1);
            if (active) c.triangle({455,y+25},{455,y+45},{470,y+35},ink);
            else if (i == 1) c.right(474,y+28,"45 S",13,gold);
            else if (i == 3) c.right(474,y+28,last_ ? "LAST RUN" : "DROP FILE",12,grey);
        }
        static constexpr const char* tips[][2] = {
            {"EXPLORE AT YOUR OWN PACE.","SAVE AND REPLAY EVERY INPUT."},
            {"SCAN FREE FLOOR IN 45 SECONDS.","EACH CONTACT COSTS 2 POINTS."},
            {"CHOOSE A COURSE AND SEED.","TUNE THE FLOOR AND MOTOR DELAY."},
            {"REPEAT OR DROP A SAVED JSON RUN.","CHANGE FLOOR, PAD OR LAG FOR B."}
        };
        for (int i=0;i<2;++i) c.text(49,652+i*29,tips[selection_][i],13,i ? grey : light);
    } else {
        c.text(48,99,"OPTIONS",30,light,2);
        const char* labels[] = {"COURSE","FLOOR","SEED","RAISED PAD","START LAG","RENDER SIZE","FIRST VIEW","DONE"};
        for (int i=0;i<8;++i) {
            int y = 154+i*63;
            bool active = selection_ == i;
            auto fg = active ? ink : light;
            c.fill({48,y,446,55},active ? mint : panel);
            c.text(66,y+19,labels[i],15,fg);
            if (i == 7) continue;
            c.text(259,y+20,"<",13,active ? ink : grey);
            auto value = options_.value(i);
            c.text(367-c.measure(value,14)/2,y+20,value,14,active ? ink : mint);
            c.right(475,y+20,">",13,active ? ink : grey);
        }
        const char* help[] = {"FIVE NATIVE SCENES","VISUAL MATERIAL ONLY","TYPE A MATERIAL SEED 0-999",
            "DRIVE OVER A BEVELLED PLATFORM","DELAY FROM REST OR REVERSAL","DISPLAY PIXELS ONLY",
            "1-4 ALSO CHANGE VIEW ON TRACK","APPLIES TO NEW DRIVES"};
        c.text(49,675,help[selection_],13,gold);
    }

    camera();
    badge(c,553,117,"GROUND TRUTH  /  PREVIEW",light);
    c.fill({536,628,704,86},panel);
    c.text(559,648,options_.value(0),20,light,1);
    c.text(559,683,"SEED "+options_.value(2)+"   /   FLOOR "+options_.value(1),12,grey,1);
    c.right(1217,650,"PAD "+options_.value(3),14,options_.raised ? gold : grey);
    c.right(1217,683,"LAG "+options_.value(4),12,grey,1);

    c.line(48,735,1240,735,edge);
    hint(48,"W S","SELECT");
    if (home) hint(239,"ENTER","OPEN",SDL_SCANCODE_RETURN);
    else hint(239,"A D","ADJUST");
    if (home) {
        hint(450,"K","SAVE LAST",SDL_SCANCODE_K);
        hint(680,"ESC","QUIT",SDL_SCANCODE_ESCAPE);
    } else hint(450,"ESC","DONE",SDL_SCANCODE_ESCAPE);
    c.right(1240,762,"CLICK OR USE KEYS",12,grey,2);
}

void Application::floor_plan(Rect box) {
    auto& c = canvas_;
    const auto& m = metrics();
    const auto& survey = m.survey;
    const auto& w = world();
    int side = zoom_ ? 2*box.w : box.w;
    double pixels = side / (2*Survey::extent);
    Vec focus = zoom_ ? w.pose.position : Vec{};
    auto point = [&](Vec p) {
        return SDL_Point{box.x+box.w/2+int(std::round((p.x-focus.x)*pixels)),
                         box.y+box.h/2+int(std::round((p.z-focus.z)*pixels))};
    };
    auto path = [&](Vec a, Vec b, Color color) {
        auto p = point(a), q = point(b);
        c.line(p.x,p.y,q.x,q.y,color);
    };
    c.clip(&box);
    c.fill(box,ink);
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
                         sample == Survey::Cell::free ? Color{30,117,114,255} : ink;
            }
        }
        SDL_UnlockTexture(grid_.get());
        auto corner = point({-Survey::extent,-Survey::extent});
        c.image(grid_.get(),{corner.x,corner.y,side,side});
        const auto& fan = survey.fan();
        for (size_t i=0;i<fan.size();++i) {
            if (i % 10 == 0) path(survey.origin(),fan[i].end,{75,238,199,128});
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
        footprint({},map.columns,map.rows,{57,55,53,255});
        if (const auto& f = map.raised_floor) footprint(f->pose,2*f->half_extent,2*f->half_extent,gold);
        for (const auto& object : map.objects)
            if (const auto& b = object.asset->collision)
                footprint(object.pose,b->width,b->depth,coral);
    }
    for (int i=-6;i<=6;++i) {
        double k = i;
        Color line{147,183,202,40};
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
    c.circle(center.x,center.y,10,ink);
    c.triangle(arrow(13,0),arrow(-6,7),arrow(-6,-7),m.in_contact ? coral : mint);
    c.clip(nullptr);
    c.text(box.x+10,box.y+10,"N",12,light);
    c.line(box.x+14,box.y+28,box.x+14,box.y+40,grey);
    c.triangle({box.x+14,box.y+26},{box.x+10,box.y+32},{box.x+18,box.y+32},light);
    c.right(box.x+box.w-9,box.y+box.h-18,"1 U",10,light);
    c.fill({box.x+box.w-10-int(pixels),box.y+box.h-24,int(pixels),2},light);
    c.text(box.x+9,box.y+box.h-18,zoom_ ? "Z  2X" : "Z  1X",10,light);
}

void Application::history() {
    auto& c = canvas_;
    const auto& m = metrics();
    c.fill({40,510,864,154},shade);
    c.text(58,527,"LAST 4 S",12,light,1);
    c.text(222,527,"COMMAND",12,gold,1);
    c.text(379,527,"TRAVEL",12,mint,1);
    c.text(508,527,"CONTACT",12,coral,1);
    c.right(886,527,"T  CLOSE",12,light,1);
    for (int i=-1;i<=1;++i) {
        int y = 604-42*i;
        c.right(127,y-6,std::to_string(100*i)+"%",11,grey);
        c.line(139,y,885,y,edge);
    }
    for (int i=0;i<=4;++i) {
        int x = 885-i*746/4;
        c.line(x,560,x,648,edge);
    }
    auto point = [&](const TracePoint& p, double value) {
        double age = world().simulation_time - p.seconds;
        return SDL_Point{885-int(std::round(746*age/Metrics::history_seconds)),
                         604-int(std::round(42*value))};
    };
    for (size_t i=1;i<m.history.size();++i) {
        const auto& a = m.history[i-1];
        const auto& b = m.history[i];
        SDL_Point from = point(a,a.command), to = point(b,b.command);
        if (b.contact) c.fill({from.x,559,std::max(1,to.x-from.x),91},{255,112,90,75});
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

void Application::comparison_bar() {
    auto& c = canvas_;
    const auto& gap = drive_->comparison()->gap;
    const auto& f = world().configuration.fidelity;
    std::string surface = f.floor_texture;
    for (char& ch : surface) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    c.fill({40,677,864,45},shade);
    c.text(53,692,alternate_ ? "B  OPTIONS" : "A  RECORDED",13,alternate_ ? gold : mint,1);
    c.text(232,693,surface+(f.raised_floor ? " + PAD" : " / FLAT")+" / "+
           number(f.startup_lag_ms,0)+" MS",12,light);
    if (!drive_->finished() || drive_->verified())
        c.right(890,693,"GAP "+number(gap.current,3)+" U   MAX "+number(gap.peak,3)+" U",12,gold);
    else c.right(890,693,"UNVERIFIED",12,coral);
}

void Application::hud() {
    auto& c = canvas_;
    const auto& drive = *drive_;
    const auto& world = this->world();
    const auto& settings = world.configuration.fidelity;
    const auto& m = metrics();
    auto f = world.fidelity_state();
    bool watch = drive.mode() == Mode::watch, replay = drive.mode() == Mode::replay;
    bool sprint = drive.mode() == Mode::sprint;
    const char* modes[] = {"FREE DRIVE","SURVEY SPRINT","REPLAY","WS WATCH"};
    mark(c,24,21);
    c.text(73,24,scenario(world),15,light,1);
    c.text(300,24,modes[int(drive.mode())],14,mint,1);
    c.text(526,24,"STEP "+std::to_string(world.frame),13,grey);
    double time = sprint ? Drive::sprint_seconds - world.simulation_time : world.simulation_time;
    c.right(920,21,clock_text(time),19,sprint && time<10 ? gold : light);
    c.circle(951,32,5,drive.paused() ? gold : mint);
    c.text(968,25,drive.finished() ? "FINISHED" : drive.paused() ? "PAUSED" : "LIVE",13,light,1);
    c.right(1256,25,"SEED "+std::to_string(world.configuration.document["materials"]["seed"].get<uint32_t>()),12,grey);

    camera();
    auto angle_label = std::to_string(int(view_)+1)+"  "+angles[int(view_)];
    bool sensor = view_ == View::front;
    badge(c,40,80,angle_label+(sensor ? "  /  CAMERA RGB" : "  /  GROUND TRUTH"),sensor ? mint : gold);
    if (drive.comparison()) comparison_bar();
    if (frame_ && frame_->matches(world,view_))
        badge(c,40,drive.comparison() ? 119 : 688,"IMAGE "+std::to_string(frame_->step)+
              (current_image() && frame_->step < world.frame ? "  /  HELD" : ""),light);
    if (trace_) history();
    else if (flash_ > 0 && !drive.paused()) {
        c.fill({24,64,896,5},coral);
        badge(c,380,626,(replay || watch) ? "CONTACT LIMITED" : "CONTACT  /  BACK OUT",coral);
    } else if (f.lag_remaining_ms > 0)
        badge(c,470,626,"ENGAGING  "+number(f.lag_remaining_ms,0)+" MS",gold);

    c.fill({936,64,320,672},panel);
    c.text(952,82,truth_ ? "GROUND TRUTH" : "KNOWN FLOOR",15,truth_ ? gold : mint,1);
    c.right(1240,83,"M  SWAP",12,grey);
    floor_plan({948,114,296,296});
    c.text(952,423,truth_ ? "COLLISION BOXES / PERIMETER" : "VIRTUAL SCAN + TRUE POSE",11,grey);
    c.line(952,451,1240,451,edge);

    if (sprint) {
        c.text(952,468,"SCORE",12,gold);
        c.right(1240,464,number(drive.score(),1),19,gold);
    } else {
        c.text(952,467,watch ? "WS COMMAND" : "TRAVEL",12,grey);
        c.right(1240,465,watch ? std::to_string(world.applied_command_sequence)
                               : number(m.distance,1)+" U",15,light);
    }
    c.text(952,497,"FREE AREA",12,grey);
    c.right(1240,495,number(m.survey.free_area(),1)+" SQ U",15,mint);
    c.text(952,527,watch ? "CONTACT" : "CONTACTS",12,grey);
    c.right(1240,525,watch ? (m.in_contact ? "YES" : "NO") : std::to_string(m.contacts),15,
            m.in_contact ? coral : light);
    c.line(952,555,1240,555,edge);

    c.text(952,577,number(f.applied_speed),28,light);
    c.text(1111,590,"U/S",13,grey);
    c.right(1240,581,world.input.forward ? "FWD" : world.input.reverse ? "REV" : "IDLE",16,gold);
    c.fill({952,627,288,5},edge);
    int steering = int(-144*world.input.steering);
    c.fill({1096+std::min(0,steering),627,std::abs(steering),5},mint);
    c.fill({1095+steering,622,3,15},light);
    c.text(952,645,"L",11,grey);
    c.text(1041,645,"STEERING",11,grey,2);
    c.right(1240,645,"R",11,grey);
    c.text(952,679,"LIFT "+number(f.lift,3)+" U",12,settings.raised_floor ? gold : grey);
    c.right(1240,679,"LAG "+number(settings.startup_lag_ms,0)+" MS",12,grey);
    c.text(952,706,"PITCH "+number(f.pitch_up*180/pi,1)+" DEG",12,grey);
    c.right(1240,706,"STEP "+number(world.configuration.fps,0)+" HZ",12,grey);

    if (watch) {
        hint(24,"C","VIEW",SDL_SCANCODE_C);
        hint(180,"M","MAP",SDL_SCANCODE_M);
        hint(340,"ESC","CLOSE",SDL_SCANCODE_ESCAPE);
        c.right(1256,761,"READ ONLY   /   CONTROL VIA WEBSOCKET",13,gold);
    } else {
        if (replay || drive.finished()) hint(24,"L","REPLAY",SDL_SCANCODE_L);
        else hint(24,"WASD","DRIVE");
        if (replay) hint(207,"B",drive.comparison() ? "SWAP A/B" : "COMPARE",SDL_SCANCODE_B);
        else if (!drive.finished()) hint(212,"SHIFT","SLOW");
        hint(377,"C","VIEW",SDL_SCANCODE_C);
        hint(492,"M","MAP",SDL_SCANCODE_M);
        if (drive.finished()) hint(599,"R","RESET",SDL_SCANCODE_R);
        else hint(599,"P",drive.paused() ? "PLAY" : "PAUSE",SDL_SCANCODE_P);
        hint(728,"T","TRACE",SDL_SCANCODE_T);
        hint(858,"K","SAVE",SDL_SCANCODE_K);
        hint(976,"ESC","MENU",SDL_SCANCODE_ESCAPE);
        if (!replay && !drive.finished()) hint(1120,"SPACE","STOP");
    }

    if (drive.paused() && !watch && !trace_) {
        c.fill({42,452,399,216},shade);
        c.fill({42,452,5,216},gold);
        std::string title = "PAUSED";
        if (drive.finished()) {
            if (replay) title = drive.verified() ? (drive.comparison() ? "A VERIFIED" : "VERIFIED") : "REPLAY DIFFERS";
            else title = sprint ? "SCORE  "+number(drive.score(),1) : "TAPE FULL";
        }
        c.text(66,473,title,22,gold,1);
        if (!drive.finished()) guide(c,66,522,"P  /  .","RESUME  /  STEP");
        else if (sprint) guide(c,66,522,"45 S","-2 PER CONTACT");
        else if (drive.comparison() && drive.verified())
            guide(c,66,522,"RMS GAP",number(drive.comparison()->gap.rms(),3)+" U");
        else guide(c,66,522,"STEP",std::to_string(world.frame));
        guide(c,66,556,"R  /  L","RESET  /  REPLAY");
        guide(c,66,590,"K",replay ? "SAVE ORIGINAL" : "SAVE RUN");
        guide(c,66,624,"ESC","MAIN MENU");
    }
}

void Application::draw() {
    shortcuts_.clear();
    canvas_.clear(ink);
    if (page_ == Page::run) hud();
    else menu();
    if (notice_seconds_ > 0) {
        if (page_ == Page::run) badge(canvas_,878-canvas_.measure(notice_,12,1),80,notice_,gold);
        else badge(canvas_,553,584,notice_,gold);
    }
    canvas_.present();
}
}
