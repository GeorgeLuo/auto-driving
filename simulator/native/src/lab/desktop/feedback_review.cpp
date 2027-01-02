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
    }
    if (!s.empty() && s.front() >= 'a' && s.front() <= 'z') s.front() -= 'a'-'A';
    return s;
}

std::string input_text(const Json& input) {
    if (input.is_null()) return "--";
    double duty = number(input,"throttle",0,1) * (int(input.at("forward") == true)-int(input.at("reverse") == true));
    return decimal_text(number(input,"steering",-1,1),2)+" / "+decimal_text(duty,2);
}

std::string detail(const Json& row) {
    if (row.contains("applied")) {
        auto s = "Steer / duty    Request "+input_text(row.at("requested"))+"    A "+input_text(row.at("applied"));
        if (!row.at("appliedB").is_null()) s += "    B "+input_text(row.at("appliedB"));
        return s;
    }
    const auto& d = row.at("details");
    if (d.is_null()) return {};
    if (d.contains("windowWidth"))
        return to_string(d.at("windowWidth").get<int>())+" x "+to_string(d.at("windowHeight").get<int>());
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
    if (d.contains("paused")) line += d.at("paused") == true ? "   Paused" : "   Playing";
    if (d.contains("playing")) line += d.at("playing") == true ? "   Playing" : "   Paused";
    return line;
}

// The requested camera and controls describe the live UI. Only an image
// from the same world belongs on its timeline. Older reports discarded
// images on every source change and did not include an epoch.
bool check_image(const Json& view, const Json& state) {
    const auto& image = view.at("image");
    if (image.is_null()) return false;
    const auto step = count(image,"frame");
    const auto frame = count(state,"frame");
    if (!view.contains("epoch")) {
        require(step <= frame,"Feedback image is from a future frame");
        return false;
    }
    const bool same = image.at("epoch")==view.at("epoch") && image.at("revision")==view.at("revision");
    const bool transition = image.at("transition").get<bool>(), current = image.at("current").get<bool>();
    const char* source = image.at("camera") != "FRONT" ? "ground-truth" :
                         state.at("remote") == true ? "local-rgb" : "camera-rgb";
    require(image.at("source") == source && image.at("held") == (current && step < frame) &&
            (transition ? !current : same && image.at("camera")==view.at("camera")),
            "Inconsistent feedback image source");
    if (!same) return false;
    require(step <= frame && image.at("scenarioId")==state.at("scenarioId") &&
            image.at("simulationTimeSeconds") <= state.at("simulationTimeSeconds") &&
            (step != frame || image.at("simulationTimeSeconds")==state.at("simulationTimeSeconds")) &&
            (!(current || step == frame) || image.at("pose")==state.at("pose")),
            "Inconsistent feedback image pose or time");
    return true;
}

// Each camera names the step of the picture that it showed. Only one that was
// still on its way may belong to another step than the position.
void check_pair(const Json& view, const Json& state) {
    const auto steps = count(state.at("schedule"),"steps");
    const auto& cameras = view.at("cameras");
    require(steps && state.at("mode") == "comparison" && state.at("frame") == view.at("frame") &&
            (cameras == "received" || cameras == "step"),"Inconsistent comparison position");
    for (const char* name : {"left","right"}) {
        const auto& pane = view.at(name);
        const auto& side = state.at(name);
        const auto& image = pane.at("image");
        require(pane.at("drive").is_null() == side.is_null(),"Feedback drive mismatch");
        if (image.is_null()) continue; // before the first picture is ready
        require(!side.is_null(),"Feedback image without a drive");
        const auto step = count(image,"step");
        const auto& expected = cameras == "received" ? side.at("imageStep") : side.at("car").at("frame");
        const bool received = step%steps == 0 && step/steps < count(side,"exposures");
        require(step <= count(side,"steps") && image.at("current") == (image.at("step") == expected) &&
                image.at("received") == received,"Inconsistent feedback image step");
        for (const auto* field : {"width","height","jpegQuality","rendering"})
            require(image.at(field) == state.at("camera").at(field),"Inconsistent feedback camera");
    }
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

    Controls controls;
    constexpr Rect photo{24,80,832,520};
    constexpr int visible = 15, top = 168, stride = 38;
    int first = 0;
    auto draw = [&] {
        SDL_Texture* image = ink_on ? inked.get() : base.get();
        c.clear(ink);
        controls.clear();
        if (full) {
            c.image(image,{0,0,w,h});
            c.present();
            return;
        }

        auto page = label(view,"page");
        auto source = page == "Run" ? label(view,"mode") : page;
        if (state.is_object()) source += "   /   "+label(state,"scenarioId");
        c.fit(24,29,352,source,17,light);
        c.fit(404,32,304,"Frame "+to_string(count(capture,"frame")),13,grey);
        bool verified = state.is_object() && state.at("verified") == true;
        c.circle(748,40,4,verified ? mint : gold);
        c.text(763,32,verified ? "State verified" : "Observation only",13,light);

        double scale = std::min(double(photo.w)/w,double(photo.h)/h);
        int width = std::max(1,int(std::round(scale*w))), height = std::max(1,int(std::round(scale*h)));
        c.image(image,{photo.x+(photo.w-width)/2,photo.y+(photo.h-height)/2,width,height});
        controls.bind(photo,SDL_SCANCODE_SPACE);
        if (controls.hovered(photo)) c.outline(photo,grey);
        for (int i=0;i<2;++i) {
            Rect tab{24+127*i,612,120,42};
            bool selected = bool(i) == ink_on;
            c.button(tab,i ? "Marked" : "Original",controls.hovered(tab),selected);
            if (!selected) controls.bind(tab,SDL_SCANCODE_SPACE);
        }
        controls.button(c,{278,612,128,42},"Full view",SDL_SCANCODE_F);
        auto context = label(view,"camera")+label(view,"tab");
        if (view.contains("image") && view.at("image").is_object()) {
            const auto& picture = view.at("image");
            if (picture.value("transition",false)) context = "Previous / "+label(picture,"camera");
            context += "   /   Image "+to_string(count(picture,"frame"));
        }
        c.fit(430,625,272,context,12,grey);
        c.right(856,625,to_string(w)+" x "+to_string(h),12,grey);

        c.fill({24,672,832,104},panel);
        const auto& selected = rows[indices[cursor]];
        c.fit(40,691,378,label(selected,"action"),15,light);
        auto frame = "Run "+to_string(count(selected,"run"))+"   /   Frame "+to_string(count(selected,"frame"));
        c.fit(448,693,392,frame,12,grey);
        auto description = detail(selected);
        if (selected.at("action") == "feedback-export") {
            auto marks = report.at("annotations").at("items").size();
            description = to_string(marks)+(marks == 1 ? " mark" : " marks")+"   /   "+
                          to_string(rows.size())+" events";
        }
        c.fit(40,733,800,description,13,light);

        for (int i=0;i<2;++i) {
            Rect tab{880+188*i,80,188,44};
            bool active = bool(i) == include_ticks;
            if (controls.hovered(tab)) c.fill(tab,raised);
            c.center(tab,i ? "All inputs" : "Interactions",14,active ? light : grey);
            c.fill({tab.x,122,tab.w,2},active ? light : edge);
            if (!active) controls.bind(tab,SDL_SCANCODE_T);
        }
        c.text(893,140,"Ago (s)",12,grey);
        c.text(984,140,"Action",12,grey);
        c.right(1244,140,"Frame",12,grey);
        int end = std::max(0,int(indices.size())-visible);
        first = std::clamp(first,std::max(0,cursor-visible+1),std::min(cursor,end));
        for (int i=first;i<std::min(first+visible,int(indices.size()));++i) {
            const auto& row = rows[indices[i]];
            int y = top+(i-first)*stride;
            Rect line{880,y,376,stride};
            bool active = i == cursor;
            if (active || controls.hovered(line)) c.fill(line,active ? raised : panel);
            if (active) c.fill({880,y,2,stride},light);
            auto age = (count(capture,"sessionUs")-count(row,"sessionUs"))/1e6;
            c.fit(893,y+11,84,decimal_text(age),12,active ? light : grey);
            c.fit(984,y+11,183,label(row,"action"),12,light);
            auto n = to_string(count(row,"frame"));
            if (n.size() > 7) n = "..."+n.substr(n.size()-5);
            c.right(1244,y+11,n,12,active ? light : grey);
        }
        c.line(880,746,1256,746,edge);
        c.right(1244,758,to_string(cursor+1)+" / "+to_string(indices.size()),12,grey);
        controls.launcher(c);
        controls.button(c,{1208,20,48,40},"x",SDL_SCANCODE_ESCAPE);
        if (controls.open) controls.menu(c,{
            {ink_on ? "Show original" : "Show marks","Space",SDL_SCANCODE_SPACE},
            {"Full view","F",SDL_SCANCODE_F},
            {include_ticks ? "Hide samples" : "Show samples","T",SDL_SCANCODE_T},
            {"History","Up / Down"},
            {"Jump a page","Page Up / Down"},
            {"First / last","Home / End"},
            {"Close","Esc",SDL_SCANCODE_ESCAPE}
        });
        c.present();
    };

    bool closing = false;
    auto key = [&](SDL_Scancode code) {
        if (!full && controls.key(code)) return;
        switch (code) {
        case SDL_SCANCODE_ESCAPE: closing = true; break;
        case SDL_SCANCODE_SPACE: ink_on = !ink_on; break;
        case SDL_SCANCODE_F:
            full = !full;
            if (SDL_RenderSetLogicalSize(renderer,full ? w : Canvas::width,full ? h : Canvas::height) < 0)
                throw std::runtime_error(SDL_GetError());
            break;
        case SDL_SCANCODE_T: include_ticks = !include_ticks; filter(indices[cursor]); break;
        case SDL_SCANCODE_UP: --cursor; break;
        case SDL_SCANCODE_DOWN: ++cursor; break;
        case SDL_SCANCODE_PAGEUP: cursor -= visible; break;
        case SDL_SCANCODE_PAGEDOWN: cursor += visible; break;
        case SDL_SCANCODE_HOME: cursor = 0; break;
        case SDL_SCANCODE_END: cursor = int(indices.size())-1; break;
        default: break;
        }
    };
    draw();
    SDL_Event e;
    while (SDL_WaitEvent(&e)) {
        bool dirty = false;
        do {
            if (e.type == SDL_QUIT || (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE))
                return;
            controls.track(e);
            if (e.type == SDL_DROPFILE || e.type == SDL_DROPTEXT) SDL_free(e.drop.file);
            if (e.type == SDL_KEYDOWN) {
                if (!e.key.repeat || Controls::repeatable(e.key.keysym.scancode)) key(e.key.keysym.scancode);
            } else if (!full && e.type == SDL_MOUSEWHEEL) {
                cursor += e.wheel.y > 0 ? -1 : 1;
            } else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
                int x = e.button.x, y = e.button.y;
                auto action = controls.click({x,y});
                if (full) key(SDL_SCANCODE_F);
                else if (action != SDL_SCANCODE_UNKNOWN) key(action);
                else if (x >= 880 && x < 1256 && y >= top && y < top+visible*stride) {
                    int row = first+(y-top)/stride;
                    if (row < int(indices.size())) cursor = row;
                }
            } else if (e.type != SDL_WINDOWEVENT && (full || e.type != SDL_MOUSEMOTION)) continue;
            if (closing) return;
            cursor = std::clamp(cursor,0,int(indices.size())-1);
            dirty = true;
        } while (SDL_PollEvent(&e));
        if (dirty) draw();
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
    if (state.is_null() && (page == "comparison" || page == "comparison-cases"))
        for (const auto* file : {"left.json","right.json"})
            require(!fs::exists(fs::symlink_status(dir/file)),"Unexpected comparison tape");
    if (page == "edit" && state.is_null()) {
        // A map without a place for the car has no world. It is in the view.
        require(ticks.empty() && frame == 0 && view.at("fits") == false && view.contains("scene") &&
                !fs::exists(fs::symlink_status(dir/"tape.json")),"Unexpected feedback drive");
    } else if (page == "inspect" || page == "connecting" || page == "comparison-cases") {
        require(state.is_null() && ticks.empty() && !fs::exists(fs::symlink_status(dir/"tape.json")) &&
                (page == "connecting" ? frame == 0 : frame == count(view,"frame")),"Unexpected feedback drive");
    } else if (page == "comparison") {
        require(ticks.empty() && frame == count(view,"frame"),"Feedback frame mismatch");
        if (!state.is_null()) {
            check_pair(view,state);
            state = verify_feedback_state(dir,state,std::move(assets));
        }
    } else {
        require(state.at("frame") == frame,"Feedback frame mismatch");
        if (page == "run") {
            const auto& source = state.at("mode") == "watch" ? state.at("observer") : state;
            require(view.at("paused") == !source.at("playing").get<bool>() &&
                    view.at("mode") == state.at("mode") && view.at("alternate") == (state.at("displayed") == "B") &&
                    view.at("comparison") == (state.contains("b") && !state.at("b").is_null()),
                    "Inconsistent feedback view");
        } else require((page == "home" || page == "options" || page == "edit") && state.at("mode") == "preview",
                       "Invalid feedback page");
        const bool same_world = check_image(view,state);
        const bool local = page == "run" && state.at("mode") != "watch";
        require(ticks.size() == (local ? std::min<uint64_t>(frame,Feedback::max_samples) : 0),
                "Unexpected feedback sample count");
        auto check = [&](const World& a, const World* b) {
            if (same_world && a.frame == view.at("image").at("frame")) {
                const auto& w = b && view.at("alternate")==true ? *b : a;
                const auto& image = view.at("image");
                require((!image.contains("objectRevision") || image.at("objectRevision")==w.object_motion().revision) &&
                        image.at("pose")==vehicle_pose_json(w.pose) &&
                        image.at("simulationTimeSeconds")==w.simulation_time,
                        "Feedback image differs from replay");
            }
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
