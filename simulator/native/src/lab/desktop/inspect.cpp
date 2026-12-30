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
constexpr Color blue{129,191,255,255}, black{4,10,17,255};
constexpr int left = 44, span = 1192;
constexpr std::array<double,5> speeds{.25,.5,1,2,4};
constexpr std::array<const char*,5> speed_labels{"0.25X","0.5X","1X","2X","4X"};
using std::to_string;

// The desktop stroke font is uppercase ASCII. Keep original records untouched.
std::string display_text(std::string s) {
    for (auto& c : s) {
        if (c >= 'a' && c <= 'z') c -= 'a'-'A';
        if ((c < 'A' || c > 'Z') && (c < '0' || c > '9') &&
            std::string_view(" -+/:.%<>_\n").find(c) == std::string_view::npos) c = ' ';
    }
    return s;
}

void fit(Canvas& c, int x, int y, int width, std::string s, int size, Color color) {
    s = display_text(s);
    std::replace(s.begin(),s.end(),'\n',' ');
    if (c.measure(s,size) > width) {
        int dots = c.measure("...",size);
        while (!s.empty() && c.measure(s,size)+dots > width) s.pop_back();
        s += "...";
    }
    c.text(x,y,s,size,color);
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
        c.fill(r,black);
        if (jpeg.empty()) {
            fit(c,r.x+16,r.y+r.h/2-6,r.w-32,status,12,coral);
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

    void key(SDL_Keycode k) {
        dirty = true;
        switch (k) {
        case SDLK_LEFT: seek(position-1); return;
        case SDLK_RIGHT: seek(position+1); return;
        case SDLK_PAGEUP: seek(position-10); return;
        case SDLK_PAGEDOWN: seek(position+10); return;
        case SDLK_HOME: seek(0); return;
        case SDLK_END: seek(last()); return;
        case SDLK_UP: scroll = std::max(0,scroll-1); return;
        case SDLK_DOWN: scroll = std::min(max_scroll,scroll+1); return;
        case SDLK_SPACE:
            playing = !playing;
            if (playing && position == last()) position = 0;
            reset_clock();
            return;
        case SDLK_s:
            speed = (speed+1)%int(speeds.size());
            reset_clock();
            return;
        case SDLK_TAB: tab = (tab+1)%int(slice_tabs.size()); break;
        default:
            if (k < SDLK_1 || k > SDLK_9) return;
            tab = k-SDLK_1;
        }
        scroll = 0;
    }

    void click(int x, int y) {
        if (y >= 620 && y <= 725) {
            dragging = true;
            scrub(x);
        } else if (y >= 65 && y < 107 && x >= 24 && x < 1256) {
            key(SDLK_1+(x-24)/137);
        } else if (y >= 740 && y < 788 && x >= 24) {
            if (x < 194) key(SDLK_SPACE);
            else if (x < 304) key(SDLK_s);
            else if (x < 374) key(SDLK_LEFT);
            else if (x < 444) key(SDLK_RIGHT);
        }
    }

    void detail(const SliceFrame& frame, Rect box, Color accent) {
        auto& selected = frame.details[tab];
        c.fill(box,panel);
        int x = box.x+16, y = box.y+14, w = box.w-32;
        c.text(x,y,display_text(slice_tabs[tab]),14,accent);
        auto ms = selected.duration_ms ? decimal_text(*selected.duration_ms)+" MS" : "TIME --";
        if (c.measure(ms,12) > 132) ms = ">99999 MS";
        c.right(x+w,y,ms,12,grey);
        c.line(x,y+27,x+w,y+27,edge);
        auto reason = selected.reason.empty() ? "Reason unavailable" : "Reason / "+selected.reason;
        // Wrap machine-readable reasons on word boundaries. The output excerpt
        // below keeps the original field names and identifiers.
        std::replace(reason.begin(),reason.end(),'_',' ');
        if (tab == 0 && selected.reason.empty()) reason = "Capture metadata";
        if (tab == 8) reason = "Mapping evidence";
        std::string output = selected.output;
        if (tab == 8 && data.a.lab)
            output = "No SLAM output\nSimulator map is stipulated\nEvaluator pose is separate";
        if (output.empty()) output = "Output unavailable";
        auto lines = wrap(c,reason,w);
        int heading = int(lines.size());
        auto body = wrap(c,output,w);
        lines.insert(lines.end(),body.begin(),body.end());
        int visible = (box.h-74)/19;
        int extra = std::max(0,int(lines.size())-visible);
        max_scroll = std::max(max_scroll,extra);
        int offset = std::min(extra,scroll);
        for (int i=offset;i<std::min(int(lines.size()),offset+visible);++i) {
            Color color = i < heading ? (selected.reason.empty() ? grey : accent) : light;
            c.text(x,y+41+(i-offset)*19,lines[i],12,color);
        }
        if (extra) {
            c.text(x,box.y+box.h-22,"UP / DOWN",10,grey,1);
            c.right(x+w,box.y+box.h-22,to_string(offset+1)+"-"+to_string(offset+visible)+" / "+
                to_string(lines.size()),11,grey);
        }
    }

    void column(const Slice& slice, const Preview& preview, int x, Color accent) {
        auto& frame = slice.frames[position];
        bool pair = data.b.has_value();
        int w = pair ? 608 : 1232;
        int start = x+(pair ? 305 : 666);
        int room = x+w-start;
        c.fill({x,119,w,42},raised);
        c.fill({x,119,4,42},accent);
        fit(c,x+16,133,w-258,(pair ? (x == 24 ? "A   /   " : "B   /   ") : "")+slice.source,14,accent);
        auto timing = frame.cycle_ms ? "CYCLE "+decimal_text(*frame.cycle_ms)+" MS" : "FRAME "+to_string(frame.index);
        if (c.measure(timing,12) <= 220) c.right(x+w-16,134,timing,12,light);
        else c.right(x+w-16,134,"CYCLE >99999 MS",12,light);
        int image_w = start-x-12;
        preview.paint(c,{x,161,image_w,pair ? 218 : 399});
        int y = pair ? 379 : 560;
        c.fill({x,y,image_w,40},panel);
        std::string caption = "No sample";
        if (!preview.jpeg.empty()) {
            bool held = position != preview.sample;
            caption = (held ? "HELD " : "FRONT ")+to_string(slice.frames[preview.sample].index)+
                      "   /   "+to_string(preview.size.width)+"X"+to_string(preview.size.height);
        }
        fit(c,x+14,y+14,image_w-28,caption,12,position != preview.sample ? gold : grey);
        // Keep sensor metadata attached to the displayed exposure on sparse rows.
        auto& detail_frame = tab == 0 && preview.sample >= 0 ? slice.frames[preview.sample] : frame;
        detail(detail_frame,{start,161,room,pair ? 258 : 231},accent);

        int bx = pair ? x : start, by = pair ? 429 : 402, bw = x+w-bx;
        c.fill({bx,by,bw,90},panel);
        const std::array<const char*,3> names{"PROPOSED","REQUESTED","APPLIED"};
        const std::array<const std::string*,3> values{&frame.proposed,&frame.requested,&frame.applied};
        c.text(bx+15,by+11,"STEERING / THROTTLE",11,grey,1);
        c.right(bx+bw-14,by+11,slice.lab ? "CHASE  +LEFT" : "HOST  +RIGHT",11,grey);
        for (int i=0;i<3;++i) {
            int u = bx+15+i*bw/3;
            c.text(u,by+35,i == 2 && !slice.lab ? "HOST APPLIED" : names[i],12,i == 2 ? accent : grey);
            fit(c,u,by+58,bw/3-16,values[i]->empty() ? "Unavailable" : *values[i],pair ? 12 : 11,light);
        }
        by += 100;
        Color stripe = slice.lab ? gold : blue;
        c.fill({bx,by,bw,600-by},panel);
        c.fill({bx,by,3,600-by},frame.contact ? coral : stripe);
        c.text(bx+16,by+10,slice.lab ? "EVALUATOR ONLY   /   AFTER STEP" : "HOST DELIVERY   /   SERVO UNMEASURED",11,stripe,1);
        auto split = frame.outcome.find('\n');
        fit(c,bx+16,by+31,bw-32,frame.outcome.empty() ? "Outcome unavailable" : frame.outcome.substr(0,split),
            12,frame.contact ? coral : light);
        if (split != std::string::npos) fit(c,bx+16,by+50,bw-32,frame.outcome.substr(split+1),12,light);
    }

    void timeline() {
        c.fill({24,615,1232,112},panel);
        int cursor = tick(position);
        c.text(left,631,"+"+decimal_text(elapsed(position)/1000)+" S   /   "+decimal_text(elapsed(last())/1000)+" S",14,light);
        c.right(1236,632,"FRAME "+to_string(frames.front().index)+" - "+to_string(frames.back().index),12,grey);
        c.text(500,633,"IMAGE",11,mint,1);
        if (data.a.lab) c.text(595,633,"CONTACT LIMIT",11,coral,1);
        for (int i=0;i<=last();++i) {
            int u = tick(i);
            if (!frames[i].image.empty()) c.line(u,660,u,672,mint);
            if (frames[i].contact) c.fill({u-1,653,3,19},coral);
            if (data.b) {
                auto& other = data.b->frames[i];
                if (!other.image.empty()) c.line(u,688,u,700,blue);
                if (other.contact) c.fill({u-1,688,3,19},coral);
            }
        }
        c.fill({left,677,span,6},edge);
        c.fill({left,677,cursor-left,6},mint);
        c.fill({cursor-1,653,3,55},light);
        c.circle(cursor,680,6,light);
        c.fill({24,741,160,43},mint);
        c.text(39,755,playing ? "SPACE   PAUSE" : "SPACE   PLAY",13,ink);
        c.fill({194,741,100,43},raised);
        c.text(206,756,std::string("S   ")+speed_labels[speed],12,light);
        for (int i=0;i<2;++i) {
            c.fill({304+i*70,741,60,43},raised);
            c.text(329+i*70,754,i ? ">" : "<",15,light);
        }
        c.text(461,757,"STEP    PG UP/DN 10    HOME/END    TAB SELECT",12,grey);
        c.right(1087,756,"ESC   CLOSE",13,light);
    }

    Json navigation() const {
        return {{"page","inspect"},{"frame",frames[position].index},{"timeMs",frames[position].time_ms},
                {"position",position},{"tab",slice_tabs[tab]},{"scroll",scroll},
                {"playing",playing},{"speed",speeds[speed]}};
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
        c.fill({24,22,5,25},mint);
        c.text(42,24,"SLICE",20,light,3);
        c.text(146,29,to_string(position+1)+" / "+to_string(frames.size()),14,grey);
        if (data.cut) c.text(338,28,"CUT "+to_string(*data.cut),14,gold);
        if (data.b) {
            bool both = !a.jpeg.empty() && !b.jpeg.empty() && a.sample == position && b.sample == position;
            bool mismatch = data.cut == frames[position].index && both && a.jpeg != b.jpeg;
            c.text(521,28,!both ? "JPEG PAIR --" : mismatch ? "CUT MISMATCH" :
                   a.jpeg == b.jpeg ? "SAME JPEG" : "DIFFERENT JPEG",14,mismatch ? coral : blue,1);
        }
        c.right(1256,27,"T   "+decimal_text(frames[position].time_ms,3)+" MS",14,light);
        for (int i=0;i<int(slice_tabs.size());++i) {
            int x = 24+137*i;
            bool selected = i == tab;
            c.fill({x,65,134,42},selected ? raised : panel);
            if (selected) c.fill({x,104,134,3},mint);
            c.text(x+9,80,to_string(i+1),11,selected ? mint : grey);
            c.text(x+23,80,display_text(slice_tabs[i]),i == 2 ? 10 : 11,selected ? mint : light);
        }
        max_scroll = 0;
        column(data.a,a,24,mint);
        if (data.b) column(*data.b,b,648,blue);
        scroll = std::min(scroll,max_scroll);
        timeline();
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
            if (dirty) draw();
            SDL_Event event;
            if (!SDL_WaitEventTimeout(&event,playing && !feedback.active() ? 5 : 250)) continue;
            do {
                bool editing = feedback.active();
                if (feedback.handle(event,frames[position].index)) {
                    dragging = false;
                    if (editing && !feedback.active()) reset_clock();
                    dirty = true;
                    if (feedback.saving()) draw();
                    continue;
                }
                if (event.type == SDL_DROPFILE) {
                    SDL_free(event.drop.file);
                    continue;
                }
                if (event.type == SDL_MOUSEMOTION && !dragging) continue;
                auto before = navigation();
                switch (event.type) {
                case SDL_QUIT: return;
                case SDL_WINDOWEVENT:
                    if (event.window.event == SDL_WINDOWEVENT_CLOSE) return;
                    dirty = true;
                    break;
                case SDL_KEYDOWN:
                    if (event.key.keysym.sym == SDLK_ESCAPE) return;
                    key(event.key.keysym.sym);
                    break;
                case SDL_MOUSEBUTTONDOWN:
                    if (event.button.button == SDL_BUTTON_LEFT) {
                        feedback.event(frames[position].index,"click",{{"x",event.button.x},{"y",event.button.y}});
                        click(event.button.x,event.button.y);
                    }
                    break;
                case SDL_MOUSEBUTTONUP: dragging = false; break;
                case SDL_MOUSEMOTION: if (dragging) scrub(event.motion.x); break;
                case SDL_MOUSEWHEEL: key(event.wheel.y > 0 ? SDLK_UP : SDLK_DOWN); break;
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
