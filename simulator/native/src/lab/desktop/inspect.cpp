#include "lab/desktop/inspect.hpp"
#include "lab/desktop/feedback.hpp"
#include "lab/files.hpp"
#include "lab/slice.hpp"
#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace sim::lab {
namespace {
using namespace palette;
constexpr int left = 44, span = 1192;
constexpr std::array<double,5> speeds{.25,.5,1,2,4};
constexpr std::array<const char*,5> speed_labels{"0.25x","0.5x","1x","2x","4x"};
using std::to_string;

// Preserve recorded field names and case in the single-stroke ASCII font.
std::string display_text(std::string s) {
    for (auto& c : s) if ((c < ' ' || c > '~') && c != '\n') c = '?';
    return s;
}

std::vector<std::string> wrap(Canvas& c, const std::string& s, int width) {
    std::vector<std::string> lines;
    std::istringstream in(display_text(s));
    for (std::string line;std::getline(in,line);) {
        std::size_t start = 0;
        while (start < line.size()) {
            std::size_t end = start, word = start;
            int w = 0;
            while (end < line.size() && (w += c.measure(std::string_view(line).substr(end,1),12)) <= width) {
                if (line[end] == ' ') word = end+1;
                ++end;
            }
            if (end < line.size() && word > start) end = word;
            lines.push_back(line.substr(start,end-start));
            start = end;
        }
    }
    return lines;
}

struct Preview {
    Texture texture{nullptr,SDL_DestroyTexture};
    std::vector<unsigned char> jpeg;
    int sample = -1;
    ImageSize size{};
    std::string status = "No image";

    void show(Canvas& c, const Slice& slice, int position) {
        int next = position;
        if (slice.lab) while (next >= 0 && slice.frames[next].image.empty()) --next;
        if (next == sample) return;
        sample = next;
        jpeg.clear();
        status = "No image";
        if (sample < 0 || slice.frames[sample].image.empty()) return;
        DecodedImage image;
        try {
            auto data = slice_jpeg(slice,sample);
            if (slice.lab) image = {slice.expected,decode_jpeg(data,slice.expected)};
            else image = read_jpeg(data);
            jpeg = std::move(data);
        } catch (const std::invalid_argument& e) {
            status = e.what();
            return;
        } catch (const std::filesystem::filesystem_error&) {
            status = "Image inaccessible";
            return;
        }
        if (!texture || image.size.width != size.width || image.size.height != size.height)
            texture = c.texture(image.size.width,image.size.height,SDL_PIXELFORMAT_RGB24);
        size = image.size;
        if (SDL_UpdateTexture(texture.get(),nullptr,image.rgb.data(),3*size.width) < 0)
            throw std::runtime_error(SDL_GetError());
    }

    void paint(Canvas& c, Rect r) const {
        c.fill(r,panel);
        if (jpeg.empty()) {
            c.fit(r.x+16,r.y+r.h/2-6,r.w-32,status,12,status == "No image" ? grey : coral);
            return;
        }
        double scale = std::min(double(r.w)/size.width,double(r.h)/size.height);
        int w = std::max(1,int(std::round(scale*size.width)));
        int h = std::max(1,int(std::round(scale*size.height)));
        c.image(texture.get(),{r.x+(r.w-w)/2,r.y+(r.h-h)/2,w,h});
    }
};

class Player {
    Canvas c;
    Controls controls;
    bool closing = false;
    Feedback feedback;
    const std::filesystem::path& saves;
    const Inspection& data;
    const std::vector<SliceFrame>& frames;
    Preview a, b;
    int position = 0, tab = 6, speed = 2, scroll = 0, max_scroll = 0;
    bool playing = false, dragging = false, dirty = true;
    double origin = 0;
    int last() const { return int(frames.size())-1; }
    double elapsed(int i) const { return frames[i].time_ms-frames.front().time_ms; }

    int tick(int i) const {
        double fraction = elapsed(last()) ? elapsed(i)/elapsed(last()) : double(i)/std::max(1,last());
        return left+int(std::round(span*fraction));
    }

    void scrub(int x) {
        int closest = 0;
        for (int i=1;i<=last();++i)
            if (std::abs(x-tick(i)) < std::abs(x-tick(closest))) closest = i;
        seek(x >= left+span ? last() : closest);
    }

    void seek(int step) {
        position = std::clamp(step,0,last());
        playing = false;
        dirty = true;
    }

    void reset_clock() {
        origin = double(SDL_GetTicks64())-elapsed(position)/speeds[speed];
    }

    void key(SDL_Scancode k) {
        dirty = true;
        if (controls.key(k)) return;
        switch (k) {
        case SDL_SCANCODE_ESCAPE: closing = true; return;
        case SDL_SCANCODE_F2: feedback.open(frames[position].index,"menu"); return;
        case SDL_SCANCODE_LEFT: seek(position-1); return;
        case SDL_SCANCODE_RIGHT: seek(position+1); return;
        case SDL_SCANCODE_PAGEUP: seek(position-10); return;
        case SDL_SCANCODE_PAGEDOWN: seek(position+10); return;
        case SDL_SCANCODE_HOME: seek(0); return;
        case SDL_SCANCODE_END: seek(last()); return;
        case SDL_SCANCODE_UP: scroll = std::max(0,scroll-1); return;
        case SDL_SCANCODE_DOWN: scroll = std::min(max_scroll,scroll+1); return;
        case SDL_SCANCODE_SPACE:
            playing = !playing;
            if (playing && position == last()) position = 0;
            reset_clock();
            return;
        case SDL_SCANCODE_S:
            speed = (speed+1)%int(speeds.size());
            reset_clock();
            return;
        case SDL_SCANCODE_TAB: tab = (tab+1)%int(slice_tabs.size()); break;
        default:
            if (k < SDL_SCANCODE_1 || k > SDL_SCANCODE_9) return;
            tab = k-SDL_SCANCODE_1;
        }
        scroll = 0;
    }

    void click(int x, int y) {
        auto action = controls.click({x,y});
        if (action != SDL_SCANCODE_UNKNOWN) key(action);
        else if (y >= 648 && y <= 721) {
            dragging = true;
            scrub(x);
        }
    }

    void detail(const SliceFrame& frame, Rect box) {
        auto& selected = frame.details[tab];
        c.fill(box,panel);
        int x = box.x+16, y = box.y+15, w = box.w-32;
        auto ms = selected.duration_ms ? decimal_text(*selected.duration_ms)+" ms" : "Time --";
        if (c.measure(ms,12) > 132) ms = ">99999 ms";
        c.right(x+w,y,ms,12,grey);

        // Keep identifiers and case in output excerpts. Wrap reasons on
        // word boundaries and scroll both sides together.
        auto reason = selected.reason;
        std::replace(reason.begin(),reason.end(),'_',' ');
        std::string output = selected.output;
        if (tab == 8 && data.a.lab)
            output = "No SLAM output\nSimulator map is stipulated\nEvaluator pose is separate";
        c.text(x,y,tab == 0 ? "Capture" : tab == 8 ? "Mapping" :
               reason.empty() ? "Reason --" : "Reason",12,grey);
        auto lines = wrap(c,reason,w);
        int heading = int(lines.size());
        auto body = wrap(c,output.empty() ? "Output unavailable" : output,w);
        lines.insert(lines.end(),body.begin(),body.end());
        int visible = (box.h-54)/20;
        int extra = std::max(0,int(lines.size())-visible);
        max_scroll = std::max(max_scroll,extra);
        int offset = std::min(extra,scroll);
        for (int i=offset;i<std::min(int(lines.size()),offset+visible);++i)
            c.text(x,y+30+(i-offset)*20,lines[i],12,i < heading ? light : grey);
        if (extra) {
            int height = box.h-14;
            int thumb = std::max(12,height*visible/int(lines.size()));
            c.fill({box.x+box.w-6,box.y+7+(height-thumb)*offset/extra,3,thumb},grey);
        }
    }

    void column(const Slice& slice, const Preview& preview, int x) {
        auto& frame = slice.frames[position];
        bool pair = data.b.has_value();
        int w = pair ? 608 : 1232;
        int image_w = pair ? 320 : 580, image_h = image_w*3/4;
        std::string side = pair ? (x == 24 ? "A    " : "B    ") : "";
        c.fit(x,132,w-216,side+display_text(slice.source),15,light);
        if (frame.cycle_ms) {
            auto timing = "Cycle "+decimal_text(*frame.cycle_ms)+" ms";
            c.right(x+w,134,c.measure(timing,12) <= 200 ? timing : "Cycle >99999 ms",12,grey);
        }
        preview.paint(c,{x,166,image_w,image_h});
        if (!preview.jpeg.empty()) {
            bool held = position != preview.sample;
            int y = 178+image_h;
            c.text(x,y,(held ? "Held " : "Front ")+to_string(slice.frames[preview.sample].index),
                   12,held ? gold : grey);
            c.right(x+image_w,y,to_string(preview.size.width)+" x "+to_string(preview.size.height),12,grey);
        }
        // Keep sensor metadata attached to the displayed exposure on sparse rows.
        auto& detail_frame = tab == 0 && preview.sample >= 0 ? slice.frames[preview.sample] : frame;
        detail(detail_frame,{x+image_w+16,166,w-image_w-16,276});

        int bx = pair ? x : x+image_w+16, bw = x+w-bx;
        c.line(bx,455,bx+bw,455,edge);
        c.text(bx,469,"Steering / throttle",12,grey);
        c.right(bx+bw,469,slice.lab ? "Chase   +left" : "Host   +right",12,grey);
        const std::array<const char*,3> names{"Proposed","Requested","Applied"};
        const std::array<const std::string*,3> values{&frame.proposed,&frame.requested,&frame.applied};
        for (int i=0;i<3;++i) {
            int u = bx+i*bw/3;
            c.text(u,496,i == 2 && !slice.lab ? "Host applied" : names[i],13,light);
            c.fit(u,520,bw/3-6,values[i]->empty() ? "Unavailable" : *values[i],12,
                  values[i]->empty() ? grey : light);
        }

        c.fill({bx,554,bw,82},panel);
        c.circle(bx+17,574,4,frame.contact ? coral : slice.lab ? gold : grey);
        c.text(bx+31,566,slice.lab ? "Evaluator only   /   After step" : "Host delivery   /   Servo unmeasured",12,light);
        auto split = frame.outcome.find('\n');
        c.fit(bx+14,590,bw-28,frame.outcome.empty() ? "Outcome unavailable" : display_text(frame.outcome.substr(0,split)),
              12,frame.contact ? coral : light);
        if (split != std::string::npos) c.fit(bx+14,611,bw-28,display_text(frame.outcome.substr(split+1)),12,grey);
    }

    void timeline() {
        int cursor = tick(position);
        for (int i=0;i<=last();++i) {
            int u = tick(i);
            if (!frames[i].image.empty()) c.fill({u-1,663,2,10},grey);
            if (frames[i].contact) c.fill({u-1,656,3,17},coral);
            if (data.b) {
                auto& other = data.b->frames[i];
                if (!other.image.empty()) c.fill({u-1,691,2,10},grey);
                if (other.contact) c.fill({u-1,691,3,17},coral);
            }
        }
        c.fill({left,680,span,4},edge);
        c.fill({left,680,cursor-left,4},light);
        c.fill({cursor-1,655,2,54},light);
        c.circle(cursor,682,6,light);

        controls.button(c,{24,734,110,44},playing ? "Pause" : "Play",SDL_SCANCODE_SPACE,playing);
        controls.button(c,{142,734,60,44},"<",SDL_SCANCODE_LEFT);
        controls.button(c,{210,734,60,44},">",SDL_SCANCODE_RIGHT);
        controls.button(c,{278,734,90,44},speed_labels[speed],SDL_SCANCODE_S);
        auto time = decimal_text(elapsed(position)/1000)+" / "+decimal_text(elapsed(last())/1000)+" s";
        c.fit(397,749,415,time,13,light);
        c.right(1256,749,"Frames "+to_string(frames.front().index)+" - "+to_string(frames.back().index),13,grey);
    }

    Json navigation() const {
        return {{"page","inspect"},{"frame",frames[position].index},{"timeMs",frames[position].time_ms},
                {"position",position},{"tab",slice_tabs[tab]},{"scroll",scroll},
                {"playing",playing},{"speed",speeds[speed]},{"controlsOpen",controls.open}};
    }

    Json feedback_context() const {
        auto column = [this](const Slice& slice, const Preview& image) {
            const auto& row = slice.frames[position];
            // These control summaries are formatted from numeric fields by
            // read_slice. Omit paths, arbitrary plugin output and raw logs.
            Json info = {{"source",slice.lab ? "lab" : "automa"},
                         {"proposed",row.proposed},{"requested",row.requested},{"applied",row.applied},
                         {"image",nullptr}};
            if (!image.jpeg.empty())
                info["image"] = {{"frame",slice.frames[image.sample].index},
                                 {"held",image.sample != position},{"width",image.size.width},
                                 {"height",image.size.height},{"jpegFnv32",recording_checksum(image.jpeg)}};
            return info;
        };
        Json view = navigation();
        view.update({{"first",frames.front().index},{"last",frames.back().index},
                     {"count",frames.size()},{"cut",data.cut ? Json(*data.cut) : Json(nullptr)},
                     {"a",column(data.a,a)},{"b",data.b ? column(*data.b,b) : Json(nullptr)}});
        return {{"view",std::move(view)},{"state",nullptr}};
    }

    void draw() {
        a.show(c,data.a,position);
        if (data.b) b.show(c,*data.b,position);
        c.clear(ink);
        controls.clear();
        c.text(24,29,"Frame "+to_string(frames[position].index),17,light);
        c.fit(268,32,232,decimal_text(frames[position].time_ms,3)+" ms",13,grey);
        if (data.cut) c.text(522,32,"Cut "+to_string(*data.cut),13,grey);
        if (data.b) {
            bool both = !a.jpeg.empty() && !b.jpeg.empty() && a.sample == position && b.sample == position;
            bool same = both && a.jpeg == b.jpeg;
            bool mismatch = both && !same && data.cut == frames[position].index;
            c.circle(744,40,4,mismatch ? coral : same ? mint : grey);
            c.text(760,32,!both ? "Pair unavailable" : mismatch ? "Cut mismatch" :
                   same ? "Same JPEG" : "Different JPEGs",13,light);
        }
        for (int i=0;i<int(slice_tabs.size());++i) {
            Rect r{24+137*i,69,136,44};
            bool hot = controls.hovered(r);
            if (hot) c.fill(r,raised);
            std::string title = slice_tabs[i];
            if (i == 8) title = "SLAM";
            else title[0] -= 'a'-'A';
            c.center(r,title,13,i == tab || hot ? light : grey);
            c.fill({r.x,r.y+r.h-2,r.w,2},i == tab ? light : edge);
            controls.bind(r,SDL_Scancode(SDL_SCANCODE_1+i));
        }
        max_scroll = 0;
        column(data.a,a,24);
        if (data.b) column(*data.b,b,648);
        scroll = std::min(scroll,max_scroll);
        timeline();
        if (!feedback.active()) controls.launcher(c);
        if (controls.open) controls.menu(c,{
            {playing ? "Pause" : "Play","Space",SDL_SCANCODE_SPACE},
            {"Change speed","S",SDL_SCANCODE_S},
            {"Step","Left / Right"},
            {"Jump ten","Page Up / Down"},
            {"First / last","Home / End"},
            {"Select tab","1 - 9 or Tab",SDL_SCANCODE_TAB},
            {"Scroll output","Up / Down"},
            {"Feedback","F2",SDL_SCANCODE_F2},
            {"Close","Esc",SDL_SCANCODE_ESCAPE}
        });
        feedback.button(c);
        if (feedback.active())
            feedback.draw(c,frames[position].index,saves,[this](const auto&) { return feedback_context(); });
        c.present();
        dirty = false;
    }

public:
    Player(SDL_Renderer* renderer, const Inspection& review, const std::filesystem::path& saves)
        : c(renderer),feedback(renderer),saves(saves),data(review),frames(data.a.frames) {
        if (data.a.lab && !data.cut && frames.front().proposed.empty()) tab = 0;
        feedback.event(frames.front().index,"inspect",navigation());
    }

    void run() {
        for (;;) {
            if (playing && !feedback.active()) {
                auto now = (double(SDL_GetTicks64())-origin)*speeds[speed];
                while (position < last() && elapsed(position+1) <= now) {
                    ++position;
                    dirty = true;
                }
                if (position == last()) playing = false;
            }
            if (closing) return;
            if (dirty) draw();
            SDL_Event event;
            if (!SDL_WaitEventTimeout(&event,playing && !feedback.active() ? 5 : 250)) continue;
            do {
                bool editing = feedback.active();
                if (!editing) controls.track(event);
                if (feedback.handle(event,frames[position].index)) {
                    dragging = false;
                    if (editing && !feedback.active()) {
                        controls.pointer = {-1,-1};
                        reset_clock();
                    }
                    dirty = true;
                    if (feedback.saving()) draw();
                    continue;
                }
                if (event.type == SDL_DROPFILE) {
                    SDL_free(event.drop.file);
                    continue;
                }
                if (event.type == SDL_MOUSEMOTION && !dragging) {
                    dirty = true;
                    continue;
                }
                auto before = navigation();
                switch (event.type) {
                case SDL_QUIT: return;
                case SDL_WINDOWEVENT:
                    if (event.window.event == SDL_WINDOWEVENT_CLOSE) return;
                    if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) dragging = false;
                    dirty = true;
                    break;
                case SDL_KEYDOWN:
                    if (!event.key.repeat || Controls::repeatable(event.key.keysym.scancode)) key(event.key.keysym.scancode);
                    break;
                case SDL_MOUSEBUTTONDOWN:
                    if (event.button.button == SDL_BUTTON_LEFT) {
                        feedback.event(frames[position].index,"click",{{"x",event.button.x},{"y",event.button.y}});
                        click(event.button.x,event.button.y);
                    }
                    break;
                case SDL_MOUSEBUTTONUP: dragging = false; break;
                case SDL_MOUSEMOTION: if (dragging) scrub(event.motion.x); break;
                case SDL_MOUSEWHEEL: key(event.wheel.y > 0 ? SDL_SCANCODE_UP : SDL_SCANCODE_DOWN); break;
                }
                auto after = navigation();
                if (before != after)
                    feedback.event(frames[position].index,dragging ? "scrub" : "inspect",std::move(after));
            } while (SDL_PollEvent(&event));
        }
    }
};
}

void inspect(SDL_Renderer* display, const std::filesystem::path& path,
             std::size_t first, std::size_t count, const std::filesystem::path& compare,
             const std::filesystem::path& saves) {
    auto recording = read_slice(path,first,count,compare);
    Player(display,recording,saves).run();
}
}
