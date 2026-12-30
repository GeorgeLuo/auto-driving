#include "lab/desktop/application.hpp"
#include "lab/feedback_state.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cctype>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
int cycle(int index, int delta, int count) { return (index + delta + count) % count; }
constexpr int home_count = 4, options_count = 8;

Json controls(Keys keys) {
    return {{"forward",keys.forward},{"reverse",keys.reverse},{"left",keys.left},{"right",keys.right},
            {"neutral",keys.brake},{"precision",keys.precision}};
}

bool driving_key(SDL_Scancode code) {
    switch (code) {
    case SDL_SCANCODE_W: case SDL_SCANCODE_UP:
    case SDL_SCANCODE_S: case SDL_SCANCODE_DOWN:
    case SDL_SCANCODE_A: case SDL_SCANCODE_LEFT:
    case SDL_SCANCODE_D: case SDL_SCANCODE_RIGHT:
    case SDL_SCANCODE_SPACE: case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT:
        return true;
    default: return false;
    }
}
}

Json Options::fidelity() const {
    Json settings = {{"floorTexture",textures[texture]},{"raisedFloor",bool(raised)},{"startupLagMs",delays[lag]}};
    if (motor) settings["driveModel"] = "rc";
    return settings;
}

CameraBudget Options::camera_budget() const {
    auto preset = camera_modes[mode];
    return sim::camera_budget({preset.width,preset.height,qualities[quality]/100.,Device(device)},rates[rate]);
}

void Options::adjust(int row, int delta) {
    switch (row) {
    case 0: course = cycle(course,delta,std::size(courses)); break;
    case 1: texture = cycle(texture,delta,std::size(textures)); break;
    case 2: seed = cycle(seed,delta,1000); break;
    case 3: raised = !raised; break;
    case 4: lag = cycle(lag,delta,std::size(delays)); break;
    case 5: width = cycle(width,delta,std::size(widths)); break;
    case 6: angle = cycle(angle,delta,std::size(angles)); break;
    case 8: motor = !motor; break;
    case 9: light = !light; break;
    case 10: mode = cycle(mode,delta,std::size(camera_modes)); break;
    case 11: device = cycle(device,delta,3); break;
    case 12: rate = cycle(rate,delta,std::size(rates)); break;
    case 13: quality = cycle(quality,delta,std::size(qualities)); break;
    case 14: record = !record; break;
    }
}

std::string Options::value(int row) const {
    switch (row) {
    case 0: return courses[course].name;
    case 1: {
        std::string result = textures[texture];
        for (char& c : result) c = char(std::toupper(static_cast<unsigned char>(c)));
        return result;
    }
    case 2: return std::to_string(seed);
    case 3: return raised ? "ON" : "OFF";
    case 4: return std::to_string(delays[lag]) + " MS";
    case 5: return std::to_string(widths[width]) + " X " + std::to_string(widths[width]*3/4);
    case 6: return angles[angle];
    case 8: return motor ? "RC CAR" : "IDEAL";
    case 9: return light ? "FAST" : "SCENE";
    case 10: return std::to_string(camera_modes[mode].width)+" X "+std::to_string(camera_modes[mode].height);
    case 11: return device == 0 ? "NATIVE" : device == 1 ? "PI 4" : "PI 4 BUSY";
    case 12: return std::to_string(rates[rate])+" HZ";
    case 13: return std::to_string(qualities[quality])+" / 100";
    case 14: return record ? "ON" : "OFF";
    default: return "";
    }
}

Application::Application(SDL_Renderer* display, fs::path resources, fs::path saves,
                         std::unique_ptr<Renderer> renderer)
    : canvas_(display), views_(std::move(renderer)), feedback_(display),
      resources_(std::move(resources)), saves_(std::move(saves)),
      assets_(std::make_shared<const AssetCatalog>(load_asset_catalog(resources_/"assets"))),
      preview_(spawn()) {}

World Application::spawn() const {
    auto config = read_json(resources_/"maps"/(std::string(courses[options_.course].file)+".json"));
    // The two bundled showcase scenes share an ID on disk. Distinguish the
    // boxes-only variant in lab exports without changing existing experiments.
    config["scenarioId"] = courses[options_.course].file;
    config["materials"]["seed"] = static_cast<unsigned>(options_.seed);
    config["fidelity"] = options_.fidelity();
    if (options_.light) {
        auto& light = config["map"]["light"];
        if (light.contains("directionals")) {
            light.erase("points");
            for (auto& source : light["directionals"]) source["shadowStrength"] = 0;
        } else light = {{"shadowStrength",0}};
    }
    return World(config,assets_);
}

void Application::replay_file(const fs::path& path) {
    start(Mode::replay,std::make_shared<Tape>(Tape::load(path)));
}

void Application::watch(World world) {
    if (feedback_.active()) return;
    bool reset = !drive_ || drive_->world().epoch != world.epoch;
    if (reset) feedback_.new_run();
    if (reset || drive_->world().frame != world.frame)
        feedback_.tick(world,nullptr,true);
    // A different display resolution must not evict a stream client's cached
    // lens sampling grid. Keep an independent one for each observed map.
    auto& config = world.configuration;
    if (drive_ && drive_->world().configuration.map == config.map)
        config.camera_sampler = drive_->world().configuration.camera_sampler;
    else {
        CameraEffects effects{config.projection.barrel_distortion, config.document.at("camera").at("vignette")};
        config.camera_sampler = std::make_shared<const CameraSampler>(effects);
    }
    if (!drive_) {
        page_ = Page::run;
        view_ = View::front;
        drive_.emplace(std::move(world),Mode::watch);
    } else {
        if (drive_->world().epoch != world.epoch) truth_ = false;
        drive_->observe(std::move(world));
    }
}

void Application::remember() {
    if (drive_ && drive_->tape() && drive_->tape()->size()) last_ = drive_->last_run();
}

void Application::start(Mode mode, std::shared_ptr<const Tape> replay) {
    if (mode == Mode::replay && !replay) replay = last_;
    if (mode == Mode::replay && !replay) {
        notify("DRIVE FIRST OR DROP A RUN FILE HERE");
        return;
    }
    queued_.clear();
    resume_after_steps_ = false;
    end_recording();
    // Keep the previous run available if a dropped file fails validation.
    drive_.emplace(replay ? World(replay->configuration(),assets_) : spawn(),mode,replay);
    alternate_ = false;
    if (replay) {
        const auto& a = drive_->world().configuration.fidelity;
        if (a.floor_texture != textures[options_.texture] || a.raised_floor != bool(options_.raised) ||
            a.startup_lag_ms != delays[options_.lag] || (a.drive_model == "rc") != bool(options_.motor)) {
            auto settings = options_.fidelity();
            settings["driveModel"] = options_.motor ? "rc" : "ideal";
            drive_->compare(settings);
        }
        last_ = std::move(replay);
    }
    feedback_.new_run();
    drive_->after_step = [this](const World& a, const World* b) { feedback_.tick(a,b); };
    keys_.fill(false);
    view_ = static_cast<View>(options_.angle);
    truth_ = false;
    trace_ = false;
    page_ = Page::run;
    flash_ = notice_seconds_ = 0;
    if (options_.record && mode != Mode::replay) begin_recording();
    feedback_.event(0,"start",navigation());
}

void Application::home() {
    queued_.clear();
    resume_after_steps_ = false;
    end_recording();
    remember();
    drive_.reset();
    alternate_ = false;
    keys_.fill(false);
    selection_ = 0;
    page_ = Page::home;
    feedback_.new_run();
    feedback_.event(0,"menu",navigation());
    notice_seconds_ = 0;
}

void Application::activate(int delta) {
    seed_digits_ = 0;
    if (page_ == Page::home) {
        switch (selection_) {
        case 0: start(Mode::drive); break;
        case 1: start(Mode::sprint); break;
        case 2: page_ = Page::options; equipment_ = false; selection_ = 0; notice_seconds_ = 0; break;
        case 3: start(Mode::replay); break;
        }
    } else if (selection_ == options_count-1) home();
    else {
        options_.adjust(selection_+(equipment_ ? 8 : 0),delta);
        if (selection_ <= (equipment_ ? 1 : 4)) preview_ = spawn();
    }
}

void Application::notify(std::string message) {
    notice_ = std::move(message);
    notice_seconds_ = 3.5;
}

Application::~Application() {
    end_recording();
    check_export(true);
}

void Application::begin_recording() {
    try {
        auto path = runs_directory(saves_)/("episode-"+new_epoch());
        recording_ = std::make_unique<Recording>(path,world(),options_.camera_budget(),make_renderer("software",1));
        drive_->before_step = [this](const World& before) {
            auto view = queued_.empty() ? view_ : queued_.front().view;
            return recording_->sample(before,angles[int(view)]);
        };
    } catch (const std::exception& error) {
        std::cerr << "Recording failed: " << error.what() << '\n';
        notify("RECORDING FAILED  /  CHECK RUNS DIRECTORY");
    }
}

// Keep the sampled key state for each paused tick. On a slow encoder a
// later key-up must not change or discard a requested step.
void Application::flush_steps() {
    while (!queued_.empty()) {
        auto old = drive_->world().frame;
        auto step = queued_.front();
        drive_->single_step(step.keys);
        if (drive_->world().frame == old) return;
        queued_.pop_front();
        if (step.save) save();
        if (step.finish) end_recording();
        if (drive_->finished()) queued_.clear();
    }
    if (resume_after_steps_) drive_->pause(false);
    resume_after_steps_ = false;
}

void Application::end_recording() {
    if (!recording_) return;
    drive_->before_step = {};
    check_export(true);
    recording_->finish(*drive_->tape());
    exporting_ = std::move(recording_);
}

void Application::check_export(bool wait) {
    if (!exporting_ || (!wait && !exporting_->done())) return;
    try {
        exporting_->join();
        if (fs::exists(exporting_->path())) {
            std::cout << "Saved episode " << exporting_->path() << std::endl;
            notify("EPISODE SAVED  /  RUNS DIRECTORY");
        }
    } catch (const std::exception& error) {
        std::cerr << "Episode export failed: " << error.what() << '\n';
        notify("EPISODE FAILED  /  K SAVES THE TAPE");
    }
    exporting_.reset();
}

bool Application::save() {
    const Tape* tape = drive_ ? drive_->tape() : last_.get();
    if (!tape || !tape->size()) { notify("NO DRIVE TO SAVE"); return false; }
    try {
        auto path = runs_directory(saves_)/("drive-"+std::to_string(monotonic_us())+".json");
        if (fs::exists(path)) throw std::runtime_error("Drive file already exists");
        tape->save(path);
        std::cout << "Saved " << path << std::endl;
        notify("SAVED  /  DRIVE-" + path.stem().string().substr(6) + ".JSON");
        return true;
    } catch (const std::exception& error) {
        std::cerr << "Save failed: " << error.what() << '\n';
        notify("SAVE FAILED  /  CHECK RUNS DIRECTORY");
        return false;
    }
}

Keys Application::keys() const {
    return {keys_[SDL_SCANCODE_W] || keys_[SDL_SCANCODE_UP],
            keys_[SDL_SCANCODE_S] || keys_[SDL_SCANCODE_DOWN],
            keys_[SDL_SCANCODE_A] || keys_[SDL_SCANCODE_LEFT],
            keys_[SDL_SCANCODE_D] || keys_[SDL_SCANCODE_RIGHT],
            keys_[SDL_SCANCODE_SPACE],keys_[SDL_SCANCODE_LSHIFT] || keys_[SDL_SCANCODE_RSHIFT]};
}

void Application::clear_controls() {
    auto held = keys();
    keys_.fill(false);
    if (held.forward || held.reverse || held.left || held.right || held.brake || held.precision)
        feedback_.event(world().frame,"controls-cleared",controls(held));
}

Json Application::navigation() const {
    if (page_ != Page::run) {
        static constexpr const char* menu[] = {"drive","sprint","options","replay"};
        static constexpr const char* track[] = {"course","floor","seed","raised","lag","width","angle","done"};
        static constexpr const char* car[] = {"motor","lighting","camera","device","rate","quality","record","done"};
        if (page_ == Page::home)
            return {{"page","home"},{"selection",menu[selection_]}};
        return {{"page","options"},{"panel",equipment_ ? "car" : "track"},
                {"selection",equipment_ ? car[selection_] : track[selection_]},
                {"value",options_.value(selection_+(equipment_ ? 8 : 0))}};
    }
    static constexpr const char* modes[] = {"drive","sprint","replay","watch"};
    return {{"page","run"},{"mode",modes[int(drive_->mode())]},{"camera",angles[int(view_)]},
            {"floor",truth_ ? "ground-truth" : "known"},{"zoom",zoom_ ? 2 : 1},{"trace",trace_},
            {"comparison",bool(drive_->comparison())},{"alternate",alternate_},{"paused",drive_->paused()},
            {"finished",drive_->finished()},{"resolution",camera_modes[options_.mode].name}};
}

Json Application::feedback_context(const fs::path& dir) const {
    if (remote_rtt_us_ && !drive_)
        return {{"view",{{"page","connecting"}}},{"state",nullptr}};
    Json view = navigation();
    if (page_ != Page::run) {
        view["replayAvailable"] = bool(last_);
        view["seedEntryDigits"] = seed_digits_;
    }
    if (drive_ && drive_->mode() == Mode::replay)
        view["sourceReplayVerified"] = drive_->finished() ? Json(drive_->verified()) : Json(nullptr);
    Json pending = Json::array();
    for (const auto& p : queued_)
        pending.push_back({{"controls",controls(p.keys)},{"camera",angles[int(p.view)]},
                           {"save",p.save},{"finish",p.finish}});
    auto settings = options_.fidelity();
    settings.update({{"course",courses[options_.course].file},{"seed",options_.seed},
                     {"driveModel",options_.motor ? "rc" : "ideal"},{"lighting",options_.light ? "fast" : "scene"},
                     {"viewWidth",widths[options_.width]},{"firstView",angles[options_.angle]},
                     {"camera",options_.camera_budget().report()},{"record",bool(options_.record)}});
    view.update({{"options",std::move(settings)},{"recording",bool(recording_)},{"exporting",bool(exporting_)},
                 {"pendingSteps",std::move(pending)},{"resumeAfterSteps",resume_after_steps_},
                 {"camera",angle() == View::preview ? "PREVIEW" : angles[int(angle())]},
                 {"image",nullptr},{"remoteRoundTripUs",remote_rtt_us_ ? Json(*remote_rtt_us_) : Json(nullptr)}});
    if (visible_image())
        view["image"] = {{"frame",frame_->step},{"width",frame_->size.width},{"height",frame_->size.height},
                         {"current",current_image()},{"held",current_image() && frame_->step < world().frame}};
    return {{"view",std::move(view)},{"state",save_feedback_state(dir,world(),drive(),alternate_,bool(remote_rtt_us_))}};
}

void Application::key(SDL_Scancode code) {
    if (page_ != Page::run) {
        if (page_ == Page::options && code == SDL_SCANCODE_TAB) {
            equipment_ = !equipment_;
            selection_ = seed_digits_ = 0;
            return;
        }
        if (page_ == Page::options && !equipment_ && selection_ == 2 && code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_0) {
            int digit = (code-SDL_SCANCODE_1+1)%10;
            options_.seed = seed_digits_ ? 10*options_.seed+digit : digit;
            seed_digits_ = (seed_digits_+1)%3;
            preview_ = spawn();
            return;
        }
        seed_digits_ = 0;
        int count = page_ == Page::home ? home_count : options_count;
        if (code == SDL_SCANCODE_ESCAPE) {
            if (page_ == Page::home) running_ = false;
            else home();
        } else if (code == SDL_SCANCODE_UP || code == SDL_SCANCODE_W)
            selection_ = cycle(selection_,-1,count);
        else if (code == SDL_SCANCODE_DOWN || code == SDL_SCANCODE_S)
            selection_ = cycle(selection_,1,count);
        else if (code == SDL_SCANCODE_RETURN || code == SDL_SCANCODE_KP_ENTER) activate();
        else if (code == SDL_SCANCODE_K) save();
        else if (page_ == Page::options) {
            if (code == SDL_SCANCODE_LEFT || code == SDL_SCANCODE_A) activate(-1);
            if (code == SDL_SCANCODE_RIGHT || code == SDL_SCANCODE_D) activate();
        }
        return;
    }
    if (code == SDL_SCANCODE_C || code == SDL_SCANCODE_TAB)
        view_ = static_cast<View>(cycle(int(view_),1,std::size(angles)));
    if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_4)
        view_ = static_cast<View>(code - SDL_SCANCODE_1);
    if (code == SDL_SCANCODE_M) truth_ = !truth_;
    if (code == SDL_SCANCODE_Z) zoom_ = !zoom_;
    if (code == SDL_SCANCODE_T && drive_->mode() != Mode::watch) trace_ = !trace_;
    if (drive_->mode() == Mode::watch) {
        if (code == SDL_SCANCODE_V) options_.adjust(10,1);
        if (code == SDL_SCANCODE_ESCAPE) running_ = false;
        return;
    }
    switch (code) {
    case SDL_SCANCODE_B:
        if (drive_->comparison()) {
            alternate_ = !alternate_;
            flash_ = 0;
        } else if (drive_->mode() == Mode::replay)
            notify("CHANGE OPTIONS BEFORE REPLAY");
        break;
    case SDL_SCANCODE_ESCAPE: home(); break;
    case SDL_SCANCODE_P:
        if (queued_.empty()) drive_->pause(!drive_->paused());
        else resume_after_steps_ = !resume_after_steps_;
        clear_controls();
        feedback_.event(world().frame,"pause-toggle",navigation());
        break;
    case SDL_SCANCODE_PERIOD:
        if (drive_->paused() && !drive_->finished()) {
            if (queued_.size() == 128) notify("STEP QUEUE FULL");
            else {
                feedback_.event(world().frame,"step-request",{{"controls",controls(keys())},{"camera",angles[int(view_)]}});
                queued_.push_back({keys(),view_});
                flush_steps();
            }
        }
        break;
    case SDL_SCANCODE_R: remember(); start(drive_->mode()); break;
    case SDL_SCANCODE_K:
        feedback_.event(world().frame,"save-tape");
        if (queued_.empty()) save();
        else queued_.back().save = true;
        break;
    case SDL_SCANCODE_F:
        feedback_.event(world().frame,"finish-episode");
        if (queued_.empty()) end_recording();
        else queued_.back().finish = true;
        break;
    case SDL_SCANCODE_L: remember(); start(Mode::replay); break;
    default: break;
    }
}

void Application::click(SDL_Point point, bool pressed) {
    if (pressed) {
        for (const auto& shortcut : shortcuts_) {
            if (SDL_PointInRect(&point,&shortcut.box)) {
                key(shortcut.action);
                return;
            }
        }
    }
    if (page_ == Page::run) {
        if (!pressed) return;
        if (point.x >= 936 && point.y >= 64 && point.y < 435) truth_ = !truth_;
        else if (point.x >= 936 && point.y >= 435 && point.y < 736) key(SDL_SCANCODE_T);
        else if (point.x >= 24 && point.x < 920 && point.y >= 64 && point.y < 736)
            key(SDL_SCANCODE_C);
        return;
    }
    if (page_ == Page::options && pressed && point.x >= 48 && point.x < 494 &&
        point.y >= 90 && point.y < 145) {
        if ((point.x >= 271) != equipment_) key(SDL_SCANCODE_TAB);
        return;
    }
    int y = page_ == Page::home ? 300 : 154;
    int stride = page_ == Page::home ? 78 : 63;
    if (point.x < 48 || point.x >= 494 || point.y < y ||
        (point.y-y) % stride >= stride-8) return;
    int row = (point.y-y) / stride;
    if (row >= (page_ == Page::home ? home_count : options_count)) return;
    if (selection_ != row) seed_digits_ = 0;
    selection_ = row;
    if (pressed) activate(point.x >= 240 && point.x < 300 ? -1 : 1);
}

void Application::handle(const SDL_Event& event) {
    bool editing = feedback_.active();
    if (feedback_.handle(event,world().frame)) {
        if (editing != feedback_.active()) clear_controls();
        // Complete export before processing another event, including a
        // second edit, a resize or a request to leave feedback.
        if (feedback_.saving()) draw();
        return;
    }
    if (event.type == SDL_QUIT || (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE)) {
        running_ = false;
        return;
    }
    if (remote_rtt_us_ && !drive_ && event.type != SDL_DROPFILE) {
        if (event.type == SDL_KEYDOWN && event.key.keysym.scancode == SDL_SCANCODE_ESCAPE)
            running_ = false;
        return;
    }
    switch (event.type) {
    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            clear_controls();
            resume_after_steps_ = false;
            if (drive_) drive_->pause(true);
            feedback_.event(world().frame,"focus-lost",navigation());
        }
        break;
    case SDL_KEYUP:
    case SDL_KEYDOWN: {
        const auto code = event.key.keysym.scancode;
        if (event.key.repeat && code != SDL_SCANCODE_PERIOD) return;
        bool down = event.type == SDL_KEYDOWN;
        if (driving_key(code) && drive_ && (drive_->mode() == Mode::drive || drive_->mode() == Mode::sprint)) {
            if (keys_.at(code) != down) {
                keys_[code] = down;
                feedback_.event(world().frame,"controls",controls(keys()));
            }
            return;
        }
        if (!down) return;
        auto before = navigation();
        key(code);
        auto after = navigation();
        if (before != after && code != SDL_SCANCODE_P)
            feedback_.event(world().frame,"navigate",std::move(after));
        break;
    }
    case SDL_MOUSEMOTION: {
        int previous = selection_;
        click({event.motion.x,event.motion.y},false);
        if (previous != selection_) feedback_.event(world().frame,"select",navigation());
        break;
    }
    case SDL_MOUSEBUTTONDOWN:
        if (event.button.button == SDL_BUTTON_LEFT) {
            int x = event.button.x, y = event.button.y;
            feedback_.event(world().frame,"click",{{"x",x},{"y",y}});
            click({x,y},true);
            feedback_.event(world().frame,"navigate",navigation());
        }
        break;
    case SDL_DROPFILE: {
        std::unique_ptr<char,decltype(&SDL_free)> file(event.drop.file,SDL_free);
        if (!file || remote_rtt_us_ || page_ != Page::home) return;
        try { replay_file(file.get()); }
        catch (const std::exception& error) {
            std::cerr << "Replay failed: " << error.what() << '\n';
            notify("INVALID RUN FILE");
        }
        break;
    }
    }
}

const World& Application::world() const {
    if (!drive_) return preview_;
    return alternate_ ? drive_->comparison()->world : drive_->world();
}

const Metrics& Application::metrics() const {
    return alternate_ ? drive_->comparison()->metrics : drive_->metrics();
}

View Application::angle() const {
    if (page_ == Page::home) return View::preview;
    if (page_ == Page::options && equipment_) return selection_ >= 2 ? View::front : View::follow;
    if (page_ == Page::options)
        return selection_ == 6 ? static_cast<View>(options_.angle) : View::follow;
    return view_;
}

bool Application::visible_image() const {
    return frame_ && frame_->matches(world(),angle(),requested_width_,requested_height_);
}

bool Application::current_image() const {
    return !awaiting_exposure_ && visible_image() && frame_->step == requested_step_;
}

void Application::update(double elapsed) {
    if (feedback_.active()) return;
    if (remote_rtt_us_ && !drive_) return;
    notice_seconds_ -= elapsed;
    flash_ -= elapsed;
    check_export(false);
    if (drive_) {
        bool was_finished = drive_->finished();
        if (!queued_.empty()) flush_steps();
        else drive_->advance(elapsed,keys());
        if (drive_->finished() && !was_finished) trace_ = false;
        if (recording_ && (drive_->finished() || recording_->done() || recording_->full(world().frame)))
            end_recording();
        if (metrics().in_contact) flash_ = .25;
    }
    update_camera();
}

void Application::update_camera() {
    const auto& w = world();
    auto budget = options_.camera_budget();
    bool front = angle() == View::front;
    int width = front ? budget.image.width : page_ == Page::run ? widths[options_.width] : 640;
    int height = front ? budget.image.height : width*3/4;
    auto now = monotonic_us();
    bool changed = w.configuration.map != requested_map_ || angle() != requested_view_ ||
                   width != requested_width_ || height != requested_height_;
    if (changed) {
        delayed_.reset();
        next_exposure_us_ = 0;
    }
    // A frame counter alone cannot change the image. Reuse stationary
    // views (including a delayed start and sustained contact).
    bool moved = requested_pose_.position.x != w.pose.position.x ||
                 requested_pose_.position.z != w.pose.position.z ||
                 requested_pose_.direction.x != w.pose.direction.x ||
                 requested_pose_.direction.z != w.pose.direction.z;
    bool car = angle() == View::follow || angle() == View::overhead;
    auto applied = w.applied_input();
    bool controls = car && (requested_steering_ != applied.steering || requested_reverse_ != applied.reverse);
    awaiting_exposure_ = !changed && (moved || controls) && now < next_exposure_us_;
    if (changed || ((moved || controls) && !awaiting_exposure_)) {
        views_.request(w,angle(),width,height,now+(front ? budget.latency_us() : 0));
        next_exposure_us_ = front ? now+budget.period_us*budget.slots : 0;
        requested_map_ = w.configuration.map;
        requested_pose_ = w.pose;
        requested_steering_ = applied.steering;
        requested_reverse_ = applied.reverse;
        requested_step_ = w.frame;
        requested_view_ = angle();
        requested_width_ = width;
        requested_height_ = height;
    }
    auto result = views_.take();
    if (result && result->matches(w,angle(),width,height))
        delayed_ = std::move(result);
    if (delayed_ && now >= delayed_->available_us) {
        if (!image_ || width != frame_->size.width || height != frame_->size.height)
            image_ = canvas_.texture(width,height,SDL_PIXELFORMAT_RGB24);
        if (SDL_UpdateTexture(image_.get(),nullptr,delayed_->rgb.data(),width*3) < 0)
            throw std::runtime_error(SDL_GetError());
        delayed_->rgb.clear();
        frame_ = std::exchange(delayed_,std::nullopt);
    }
}
}
