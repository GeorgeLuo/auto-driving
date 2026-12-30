#include "lab/desktop/feedback.hpp"
#include "lab/desktop/feedback_image.hpp"
#include "lab/feedback_state.hpp"
#include "lab/files.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
using namespace palette;
using std::to_string;

void require(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}

uint64_t count(const Json& object, const char* key) {
    const auto& value = object.at(key);
    require(value.is_number_unsigned(),"Invalid feedback counter");
    return value.get<uint64_t>();
}

DecodedImage image(const fs::path& file, const Json& capture, const char* checksum) {
    auto result = read_feedback_png(file);
    require(capture.at("width") == result.size.width && capture.at("height") == result.size.height &&
            recording_checksum(result.rgb) == count(capture,checksum),"Feedback image mismatch");
    return result;
}

// Inspect evidence, never dispatch recorded actions or follow paths from a
// report. The two rings can omit different prefixes of the same session.
std::vector<const Json*> check_timeline(const Json& timeline, const Json& capture) {
    const auto& rows = timeline.at("entries");
    require(rows.is_array() && !rows.empty() && rows.size() <= Feedback::max_events+Feedback::max_samples,
            "Invalid feedback history size");
    std::vector<const Json*> ticks;
    uint64_t id = 0, us = 0, run = 0, samples = 0;
    for (const auto& row : rows) {
        require(count(row,"id") > id && count(row,"sessionUs") >= us && count(row,"run") >= run,
                "Unordered feedback history");
        id = count(row,"id");
        us = count(row,"sessionUs");
        run = count(row,"run");
        count(row,"frame");
        const auto& action = row.at("action");
        require(action.is_string() && action != "" && action.get_ref<const std::string&>().size() <= 32,
                "Invalid feedback action");
        if (action == "tick" || action == "observer-sample") {
            ++samples;
            require(row.at("applied").is_object() && row.at("timeSeconds").is_number() &&
                    (action == "tick" ? row.at("requested").is_object() : row.at("requested").is_null()),
                    "Invalid control sample");
            if (action == "tick" && run == capture.at("run")) ticks.push_back(&row);
        }
    }
    const auto dropped = count(timeline,"omittedInteractions");
    require(id >= rows.size() && id-rows.size() >= dropped &&
            id-rows.size()-dropped == count(timeline,"omittedSamples") &&
            samples <= Feedback::max_samples && rows.size()-samples <= Feedback::max_events,
            "Incorrect feedback history counts");
    require(rows.back().at("action") == "feedback-export" && rows.back().at("frame") == capture.at("frame") &&
            us == count(capture,"sessionUs") && us >= count(capture,"openedUs") &&
            run == count(capture,"run"),"Feedback does not end at capture");
    return ticks;
}

// Keep captured text inert and bounded in a single display line.
std::string label(const Json& object, const char* key) {
    auto it = object.find(key);
    if (it == object.end() || !it->is_string()) return {};
    auto s = it->get_ref<const std::string&>().substr(0,40);
    for (char& c : s) {
        if (c < ' ' || c > '~') c = '?';
        else if (c == '-') c = ' ';
        else if (c >= 'a' && c <= 'z') c -= 'a'-'A';
    }
    return s;
}

std::string input_text(const Json& input) {
    if (input.is_null()) return "--";
    double duty = number(input,"throttle",0,1) * (int(input.at("forward") == true)-int(input.at("reverse") == true));
    return decimal_text(number(input,"steering",-1,1),2)+" / "+decimal_text(duty,2);
}

std::string detail(const Json& row) {
    if (row.contains("applied")) {
        auto s = "STEER / DUTY    REQ "+input_text(row.at("requested"))+"    A "+input_text(row.at("applied"));
        if (!row.at("appliedB").is_null()) s += "    B "+input_text(row.at("appliedB"));
        return s;
    }
    const auto& d = row.at("details");
    if (d.is_null()) return {};
    if (d.contains("windowWidth"))
        return to_string(d.at("windowWidth").get<int>())+" X "+to_string(d.at("windowHeight").get<int>());
    if (d.contains("forward")) {
        std::string held;
        for (auto key : {"forward","reverse","left","right","neutral","precision"})
            if (d.at(key) == true) held += std::string(key)+"  ";
        return held.empty() ? "released" : held;
    }
    if (d.contains("x")) return "X "+to_string(d.at("x").get<int>())+"  Y "+to_string(d.at("y").get<int>());
    std::string line;
    for (auto key : {"page","mode","panel","selection","value","camera","floor","tab","source"}) {
        auto part = label(d,key);
        if (!part.empty()) line += (line.empty() ? "" : "   /   ")+part;
    }
    if (d.contains("paused")) line += d.at("paused") == true ? "   PAUSED" : "   PLAYING";
    if (d.contains("playing")) line += d.at("playing") == true ? "   PLAYING" : "   PAUSED";
    return line;
}

// Both views use the recorded pixels. Selecting an older input inspects
// the log only, so a held camera frame never becomes a fabricated exposure.
void present(SDL_Renderer* renderer, const Json& report, const DecodedImage& clean, const DecodedImage& marked) {
    Canvas c(renderer);
    const auto [w,h] = clean.size;
    auto upload = [&](const DecodedImage& pixels) {
        auto result = c.texture(w,h,SDL_PIXELFORMAT_RGB24);
        if (SDL_UpdateTexture(result.get(),nullptr,pixels.rgb.data(),3*w) < 0)
            throw std::runtime_error(SDL_GetError());
        return result;
    };
    auto base = upload(clean), inked = upload(marked);
    const auto& capture = report.at("capture");
    const auto& state = report.at("state");
    const auto& view = report.at("view");
    const auto& rows = report.at("timeline").at("entries");
    bool ink_on = true, full = false, include_ticks = false;
    std::vector<int> indices;
    int cursor = 0;
    auto filter = [&](int selected) {
        indices.clear();
        for (int i=0;i<int(rows.size());++i) {
            auto& action = rows[i].at("action");
            if (include_ticks || (action != "tick" && action != "observer-sample")) indices.push_back(i);
        }
        cursor = int(std::lower_bound(indices.begin(),indices.end(),selected)-indices.begin());
    };
    filter(int(rows.size())-1);

    constexpr int visible = 15, top = 144, stride = 38;
    int first = 0;
    auto fit = [&](int x, int y, int width, std::string s, int size, Color color) {
        if (c.measure(s,size) > width) {
            while (!s.empty() && c.measure(s+"...",size) > width) s.pop_back();
            s += "...";
        }
        c.text(x,y,s,size,color);
    };
    auto draw = [&] {
        SDL_Texture* image = ink_on ? inked.get() : base.get();
        c.clear(ink);
        if (full) {
            c.image(image,{0,0,w,h});
            c.present();
            return;
        }
        c.fill({24,24,5,27},mint);
        c.text(42,26,"FEEDBACK",21,light,3);
        auto page = label(view,"page");
        auto source = page == "RUN" ? label(view,"mode") : page;
        if (state.is_object()) source += "   /   "+label(state,"scenarioId");
        fit(244,30,281,source,14,mint);
        fit(550,30,247,"FRAME "+to_string(count(capture,"frame")),14,grey);
        bool verified = state.is_object() && state.at("verified") == true;
        c.right(1256,29,verified ? "CAPTURE VERIFIED" : "OBSERVATION ONLY",15,verified ? mint : gold,1);
        c.fill({24,77,800,500},{4,10,17,255});
        double scale = std::min(800./w,500./h);
        int width = std::max(1,int(std::round(scale*w))), height = std::max(1,int(std::round(scale*h)));
        c.image(image,{24+(800-width)/2,77+(500-height)/2,width,height});
        c.fill({24,577,800,45},raised);
        c.text(41,593,ink_on ? "ANNOTATED" : "ORIGINAL",13,ink_on ? mint : light,1);
        auto context = label(view,"camera")+label(view,"tab");
        if (view.contains("image") && view.at("image").is_object())
            context += "   /   IMAGE "+to_string(count(view.at("image"),"frame"));
        fit(241,593,353,context,13,light);
        c.right(807,593,to_string(w)+" X "+to_string(h),13,grey);
        c.fill({24,634,800,93},panel);
        const auto& selected = rows[indices[cursor]];
        fit(41,649,387,label(selected,"action"),14,mint);
        auto frame = "RUN "+to_string(count(selected,"run"))+"   /   FRAME "+to_string(count(selected,"frame"));
        fit(456,649,350,frame,12,grey);
        auto description = detail(selected);
        if (selected.at("action") == "feedback-export")
            description = to_string(report.at("annotations").at("items").size())+" MARKS    /    "+
                          to_string(rows.size())+" EVENTS    /    SPACE TO COMPARE";
        fit(41,690,770,description,13,light);

        c.fill({840,77,416,650},panel);
        c.text(856,94,include_ticks ? "ALL INPUTS" : "INTERACTIONS",15,light,1);
        c.right(1238,95,to_string(cursor+1)+" / "+to_string(indices.size()),13,mint);
        c.text(856,123,"SEC AGO",10,grey,1);
        c.text(960,123,"ACTION",10,grey,1);
        c.right(1238,123,"FRAME",10,grey,1);
        first = std::clamp(cursor-visible/2,0,std::max(0,int(indices.size())-visible));
        for (int i=first;i<std::min(first+visible,int(indices.size()));++i) {
            const auto& row = rows[indices[i]];
            int y = top+(i-first)*stride;
            bool active = i == cursor;
            if (active) {
                c.fill({840,y,416,stride},raised);
                c.fill({840,y,3,stride},mint);
            }
            auto age = (count(capture,"sessionUs")-count(row,"sessionUs"))/1e6;
            fit(856,y+13,90,decimal_text(age),12,active ? mint : grey);
            fit(960,y+13,187,label(row,"action"),12,active ? mint : light);
            auto n = to_string(count(row,"frame"));
            if (n.size() > 7) n = "..."+n.substr(n.size()-5);
            c.right(1238,y+13,n,12,active ? light : grey);
        }
        c.text(24,762,"SPACE   SWAP",13,light);
        c.text(222,762,"F   FULL VIEW",13,light);
        c.text(413,762,include_ticks ? "T   HIDE TICKS" : "T   SHOW TICKS",13,light);
        c.text(630,762,"UP / DOWN   HISTORY",13,light);
        c.right(1256,762,"ESC   CLOSE",13,grey);
        c.present();
    };
    draw();
    SDL_Event e;
    while (SDL_WaitEvent(&e)) {
        if (e.type == SDL_QUIT || (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE))
            return;
        if (e.type == SDL_DROPFILE || e.type == SDL_DROPTEXT) SDL_free(e.drop.file);
        if (e.type == SDL_KEYDOWN) {
            switch (e.key.keysym.sym) {
            case SDLK_ESCAPE: return;
            case SDLK_SPACE: ink_on = !ink_on; break;
            case SDLK_f:
                full = !full;
                if (SDL_RenderSetLogicalSize(renderer,full ? w : Canvas::width,full ? h : Canvas::height) < 0)
                    throw std::runtime_error(SDL_GetError());
                break;
            case SDLK_t: include_ticks = !include_ticks; filter(indices[cursor]); break;
            case SDLK_UP: --cursor; break;
            case SDLK_DOWN: ++cursor; break;
            case SDLK_PAGEUP: cursor -= visible; break;
            case SDLK_PAGEDOWN: cursor += visible; break;
            case SDLK_HOME: cursor = 0; break;
            case SDLK_END: cursor = int(indices.size())-1; break;
            default: continue;
            }
        } else if (!full && e.type == SDL_MOUSEWHEEL) {
            cursor += e.wheel.y > 0 ? -1 : 1;
        } else if (!full && e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
            int x = e.button.x, y = e.button.y;
            if (x >= 840 && x < 1256 && y >= top && y < top+visible*stride)
                cursor = first+(y-top)/stride;
            if (x >= 24 && x < 824 && y >= 77 && y < 622) ink_on = !ink_on;
        } else if (e.type != SDL_WINDOWEVENT) continue;
        cursor = std::clamp(cursor,0,int(indices.size())-1);
        draw();
    }
    throw std::runtime_error(SDL_GetError());
}
}

Json review_feedback(const fs::path& dir, std::shared_ptr<const AssetCatalog> assets, SDL_Renderer* display) {
    require(fs::is_directory(fs::symlink_status(dir)),"Expected a feedback directory");
    auto report = recording_json(read_recording_file<std::string>(dir/"report.json",Feedback::max_bytes),48,600000);
    auto checksum = count(report,"reportFnv32");
    report.erase("reportFnv32");
    require(report.at("classification") == "non-sensor" && report.at("kind") == "feedback" &&
            report.at("version") == 1 && recording_checksum(report.dump()) == checksum,"Invalid feedback report");
    const auto& capture = report.at("capture");
    const auto& view = report.at("view");
    const auto& timeline = report.at("timeline");
    const auto& marks = report.at("annotations").at("items");
    require(capture.at("logicalWidth") == Canvas::width && capture.at("logicalHeight") == Canvas::height &&
            marks.is_array() && marks.size() <= 128,"Invalid feedback canvas");
    auto ticks = check_timeline(timeline,capture);
    auto frame = count(capture,"frame");
    auto& state = report.at("state");
    const auto& page = view.at("page");
    if (page == "inspect" || page == "connecting") {
        require(state.is_null() && ticks.empty() && !fs::exists(fs::symlink_status(dir/"tape.json")) &&
                (page == "inspect" ? frame == count(view,"frame") : frame == 0),"Unexpected feedback drive");
    } else {
        require(state.at("frame") == frame,"Feedback frame mismatch");
        if (page == "run") {
            const auto& source = state.at("mode") == "watch" ? state.at("observer") : state;
            require(view.at("paused") == !source.at("playing").get<bool>() &&
                    view.at("mode") == state.at("mode") && view.at("alternate") == (state.at("displayed") == "B") &&
                    view.at("comparison") == (state.contains("b") && !state.at("b").is_null()),
                    "Inconsistent feedback view");
            if (!view.at("image").is_null())
                require(count(view.at("image"),"frame") <= frame,"Feedback image is from a future frame");
        } else require((page == "home" || page == "options") && state.at("mode") == "preview",
                       "Invalid feedback page");
        const bool local = page == "run" && state.at("mode") != "watch";
        require(ticks.size() == (local ? std::min<uint64_t>(frame,Feedback::max_samples) : 0),
                "Unexpected feedback sample count");
        auto check = [&](const World& a, const World* b) {
            if (a.frame <= frame-ticks.size()) return;
            const auto& tick = *ticks.at(a.frame-(frame-ticks.size())-1);
            require(tick.at("frame") == a.frame && tick.at("timeSeconds") == a.simulation_time &&
                    tick.at("requested") == recorded_input(a.input) &&
                    tick.at("applied") == recorded_input(a.applied_input()) &&
                    tick.at("appliedB") == (b ? recorded_input(b->applied_input()) : Json(nullptr)),
                    "Feedback controls differ from replay");
        };
        state = verify_feedback_state(dir,state,std::move(assets),check);
    }
    auto clean = image(dir/"view.png",capture,"viewRgbFnv32");
    auto marked = image(dir/"annotated.png",capture,"annotatedRgbFnv32");
    if (display) present(display,report,clean,marked);
    return {{"kind","feedback"},{"classification","non-sensor"},{"state",state},{"view",view},
            {"capture",capture},{"pixelsVerified",true},{"samplesVerified",ticks.size()},
            {"marks",marks.size()},{"events",timeline.at("entries").size()}};
}
}
