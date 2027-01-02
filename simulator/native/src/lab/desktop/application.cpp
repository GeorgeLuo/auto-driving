#include "lab/desktop/application.hpp"
#include "lab/feedback_state.hpp"
#include "core/lens.hpp"
#include "lab/scene.hpp"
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

Json controls(Keys keys) {
    return {{"forward",keys.forward},{"reverse",keys.reverse},{"left",keys.left},{"right",keys.right},
            {"neutral",keys.brake},{"precision",keys.precision}};
}

const char* camera_name(View view) {
    return view == View::preview ? "PREVIEW" : angles[int(view)];
}

bool holds_scene(const fs::path& path) {
    try {
        const auto document = read_scene(path);
        return document.contains("scenarioId") && document.contains("map");
    } catch (const std::exception&) { return false; }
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
    settings["objectMotion"] = object_motion;
    if (motor) settings["driveModel"] = "rc";
    return settings;
}

CameraBudget Options::camera_budget() const {
    auto preset = camera_modes[mode];
    return sim::camera_budget({preset.width,preset.height,jpeg_quality(),Device(device),
                               Rendering(rendering)},rates[rate]);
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
    case 9: light = cycle(light,delta,3); break;
    case 10: mode = cycle(mode,delta,std::size(camera_modes)); break;
    case 11: device = cycle(device,delta,3); break;
    case 12: rate = cycle(rate,delta,std::size(rates)); break;
    case 13: quality = cycle(quality,delta,std::size(qualities)); break;
    case 14: record = !record; break;
    case 16:
        rendering = cycle(rendering,delta,3);
        if (rendering) last_camera = rendering;
        break;
    case 17: lens = !lens; break;
    case 18: object_motion = !object_motion; break;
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
    case 9: return light == 0 ? "SCENE" : light == 1 ? "FAST" : "DIM";
    case 10: return std::to_string(camera_modes[mode].width)+" X "+std::to_string(camera_modes[mode].height);
    case 11: return device == 0 ? "NATIVE" : device == 1 ? "PI 4" : "PI 4 BUSY";
    case 12: return std::to_string(rates[rate])+" HZ";
    case 13: return std::to_string(qualities[quality])+" / 100";
    case 14: return record ? "ON" : "OFF";
    case 16: return Rendering(rendering) == Rendering::picar_v1 ? "PICAR V1" : rendering ? "PICAR" : "STANDARD";
    case 17: return lens ? "PICAR" : "MAP";
    case 18: return object_motion ? "ON" : "OFF";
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
    // Settings of the scene and the lens travel with the tape. Standard
    // rendering ignores the light level.
    if (options_.light == 2) config["map"]["light"]["lux"] = 20;
    if (options_.lens) config["camera"]["fisheyeFovDegrees"] = 119;
    if (options_.light == 1) {
        auto& light = config["map"]["light"];
        if (light.contains("directionals")) {
            light.erase("points");
            for (auto& source : light["directionals"]) source["shadowStrength"] = 0;
        } else light = {{"shadowStrength",0}};
    }
    return World(config,assets_);
}

void Application::edit(const fs::path& map) {
    // The camera of a lockstep drive without other options.
    const ImageRequest camera{320,240,.8,Device::native,Rendering(options_.rendering)};
    auto editor = std::make_unique<Editor>(canvas_,controls_,assets_,resources_,runs_path(saves_),camera);
    if (map.empty()) editor->choose();
    else editor->open(map);
    editor_ = std::move(editor);
    page_ = Page::edit;
    controls_.open = false;
    controls_.clear();
    notice_seconds_ = 0;
    feedback_.new_run();
    feedback_.event(0,"edit",navigation());
}

void Application::edit_event(const SDL_Event& event) {
    // Keep what changed in the scenario, never the text while it is typed.
    const bool act = event.type == SDL_KEYDOWN || event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP;
    const auto before = act ? navigation() : Json();
    editor_->handle(event);
    if (act)
        if (auto after = navigation(); after != before) feedback_.event(0,"edit",std::move(after));
    switch (editor_->wish()) {
    case Editor::Wish::drive:
        options_.rendering = int(editor_->rendering());
        start(Mode::drive);
        break;
    case Editor::Wish::feedback: feedback_.open(0,"menu"); break;
    case Editor::Wish::leave:
        editor_.reset();
        home();
        selection_ = home_count-1;
        break;
    case Editor::Wish::quit: running_ = false; break;
    case Editor::Wish::none: break;
    }
}

void Application::replay_file(const fs::path& path, bool use_recorded) {
    start(Mode::replay,std::make_shared<Tape>(Tape::load(path)),use_recorded);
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
        if (drive_->world().epoch != world.epoch) {
            truth_ = false;
            zoom_ = 1;
        }
        drive_->observe(std::move(world));
    }
}

void Application::remember() {
    if (drive_ && drive_->tape() && drive_->tape()->size()) last_ = drive_->last_run();
}

void Application::start(Mode mode, std::shared_ptr<const Tape> replay, bool use_recorded) {
    if (mode == Mode::replay && !replay) replay = last_;
    if (mode == Mode::replay && !replay) {
        notify("Drive first or drop a saved JSON run here");
        return;
    }
    queued_.clear();
    resume_after_steps_ = false;
    end_recording();
    // Keep the previous run available if a dropped file fails validation.
    drive_.emplace(replay ? World(replay->configuration(),assets_) : editor_ ? editor_->start().value() : spawn(),mode,replay);
    use_recorded_ = use_recorded;
    alternate_ = false;
    // The options say nothing about a map from the editor.
    if (replay && !editor_) {
        const auto& a = drive_->world().configuration.fidelity;
        if (a.floor_texture != textures[options_.texture] || a.raised_floor != bool(options_.raised) ||
            (a.object_motion != options_.object_motion && !drive_->world().object_motion().objects.empty()) ||
            a.startup_lag_ms != delays[options_.lag] || (a.drive_model == "rc") != bool(options_.motor)) {
            auto settings = options_.fidelity();
            settings["driveModel"] = options_.motor ? "rc" : "ideal";
            drive_->compare(settings);
        }
    }
    if (replay) last_ = std::move(replay);
    feedback_.new_run();
    drive_->after_step = [this](const World& a, const World* b) { feedback_.tick(a,b); };
    keys_.fill(false);
    view_ = static_cast<View>(options_.angle);
    truth_ = false;
    zoom_ = std::min(zoom_,2);
    trace_ = details_ = false;
    touch_ = {};
    page_ = Page::run;
    controls_.open = false;
    controls_.clear();
    notice_seconds_ = 0;
    if (mode == Mode::sprint) drive_->pause(true);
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
    page_ = editor_ ? Page::edit : Page::home;
    controls_.open = false;
    controls_.clear();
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
        case 4: edit(); break;
        }
    } else if (selection_ == options_count()-1) home();
    else {
        const int row = option_row(selection_);
        options_.adjust(row,delta);
        if (row <= 4 || row == 8 || row == 9 || row == 17 || row == 18) preview_ = spawn();
    }
}

void Application::notify(std::string message, double seconds) {
    notice_ = std::move(message);
    notice_seconds_ = seconds;
}

// The countdown starts with the first driving input.
bool Application::sprint_ready() const {
    return drive_ && drive_->mode() == Mode::sprint && drive_->paused() && !drive_->world().frame;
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
        notify("Recording failed. Check the runs directory.");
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
            notify("Episode saved in runs");
        }
    } catch (const std::exception& error) {
        std::cerr << "Episode export failed: " << error.what() << '\n';
        notify("Export failed. Press K to save the drive.");
    }
    exporting_.reset();
}

bool Application::save() {
    const Tape* tape = drive_ ? drive_->tape() : last_.get();
    if (!tape || !tape->size()) { notify("No drive to save"); return false; }
    try {
        auto path = runs_directory(saves_)/("drive-"+std::to_string(monotonic_us())+".json");
        if (fs::exists(path)) throw std::runtime_error("Drive file already exists");
        tape->save(path);
        std::cout << "Saved " << path << std::endl;
        notify("Saved "+path.filename().string());
        return true;
    } catch (const std::exception& error) {
        std::cerr << "Save failed: " << error.what() << '\n';
        notify("Save failed. Check the runs directory.");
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
    if (page_ == Page::edit) return editor_->describe();
    if (page_ != Page::run) {
        static constexpr const char* menu[] = {"drive","sprint","options","replay","edit"};
        static constexpr const char* track[] = {"course","floor","seed","raised","lag","width","angle","objectMotion","done"};
        static constexpr const char* car[] = {"motor","lighting","rendering","lens","camera","device","rate","quality",
                                                "record","done"};
        if (page_ == Page::home)
            return {{"page","home"},{"selection",menu[selection_]}};
        return {{"page","options"},{"panel",equipment_ ? "car" : "track"},
                {"selection",equipment_ ? car[selection_] : track[selection_]},
                {"value",options_.value(option_row(selection_))}};
    }
    static constexpr const char* modes[] = {"drive","sprint","replay","watch"};
    return {{"page","run"},{"mode",modes[int(drive_->mode())]},{"camera",angles[int(view_)]},
            {"floor",truth_ ? "ground-truth" : "known"},{"zoom",zoom_},
            {"mapMagnification",map_magnification()},{"trace",trace_},
            {"comparison",bool(drive_->comparison())},{"alternate",alternate_},{"paused",drive_->paused()},
            {"finished",drive_->finished()},{"resolution",tape_camera() ? "tape" : camera_modes[options_.mode].name},
            {"rendering",rendering_name(display_camera().image.rendering)},
            {"details",trace_ || details_}};
}

Json Application::feedback_context(const fs::path& dir) const {
    if (remote_rtt_us_ && !drive_)
        return {{"view",{{"page","connecting"}}},{"state",nullptr}};
    Json view = navigation();
    view["controlsOpen"] = controls_.open;
    if (page_ == Page::edit) {
        if (const auto start = editor_->start()) return {{"view",std::move(view)},{"state",save_feedback_state(dir,*start,nullptr,false,false)}};
        // Without a start there is no world, but the scenario explains why.
        view["scene"] = editor_->scene() ? editor_->scene()->document() : Json(nullptr);
        return {{"view",std::move(view)},{"state",nullptr}};
    }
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
                     {"driveModel",options_.motor ? "rc" : "ideal"},{"lighting",options_.light == 0 ? "scene" : options_.light == 1 ? "fast" : "dim"},
                     {"rendering",rendering_name(Rendering(options_.rendering))},{"lens",options_.lens ? "picar" : "map"},
                     {"viewWidth",widths[options_.width]},{"firstView",angles[options_.angle]},
                     {"camera",options_.camera_budget().report()},{"record",bool(options_.record)}});
    view.update({{"options",std::move(settings)},{"recording",bool(recording_)},{"exporting",bool(exporting_)},
                 {"pendingSteps",std::move(pending)},{"resumeAfterSteps",resume_after_steps_},
                 {"camera",camera_name(angle())},{"epoch",world().epoch},{"revision",world().revision},
                 {"image",nullptr},{"remoteRoundTripUs",remote_rtt_us_ ? Json(*remote_rtt_us_) : Json(nullptr)}});
    if (frame_) {
        // This describes the actual texture, even on a view switch, restart
        // or A/B swap before the first frame of the new source is ready.
        const auto& f = *frame_;
        const auto& camera = f.camera;
        const auto fisheye = camera.projection.fisheye_fov_degrees;
        const double vertical = fisheye > 0 ? fisheye_vertical_fov(fisheye,f.size)
                                            : camera.projection.vertical_fov_degrees;
        view["image"] = {{"frame",f.step},{"width",f.size.width},{"height",f.size.height},
            {"current",current_image()},{"held",current_image() && f.step < world().frame},
            {"transition",switching()},{"camera",camera_name(f.view)},{"epoch",f.epoch},
            {"scenarioId",f.scenario},{"revision",f.revision},{"simulationTimeSeconds",f.seconds},
            {"source",f.view != View::front ? "ground-truth" : remote_rtt_us_ ? "local-rgb" : "camera-rgb"},
            {"pose",vehicle_pose_json(f.pose)},
            {"optics",{{"x",camera.position.x},{"y",camera.position.y},{"z",camera.position.z},
                       {"directionX",camera.direction.x},{"directionZ",camera.direction.z},
                       {"pitchDownRadians",camera.projection.pitch_down},
                       {"verticalFovDegrees",vertical},{"fisheyeFovDegrees",fisheye}}}};
        view["image"]["objectRevision"] = f.object_revision;
        if (f.view == View::front) {
            view["image"]["rendering"] = rendering_name(f.rendering);
            if (f.rendering == Rendering::picar) view["image"]["surfaceVersion"] = 2;
            if (f.jpeg_quality > 0) view["image"]["jpegQuality"] = f.jpeg_quality;
            if (lockstep() && !switching()) {
                view["image"]["tapeCamera"] = tape_camera();
                view["image"]["exposureStep"] = exposure_step();
            }
        }
    }
    return {{"view",std::move(view)},{"state",save_feedback_state(dir,world(),drive(),alternate_,bool(remote_rtt_us_))}};
}

void Application::key(SDL_Scancode code) {
    if (controls_.key(code)) return;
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
        int count = page_ == Page::home ? home_count : options_count();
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
        } else {
            const bool next = code == SDL_SCANCODE_RIGHT || code == SDL_SCANCODE_D;
            if (next || code == SDL_SCANCODE_LEFT || code == SDL_SCANCODE_A) {
                options_.adjust(0,next ? 1 : -1);
                preview_ = spawn();
            }
        }
        return;
    }
    const auto previous = view_;
    if (code == SDL_SCANCODE_C || code == SDL_SCANCODE_TAB)
        view_ = static_cast<View>(cycle(int(view_),1,std::size(angles)));
    if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_4)
        view_ = static_cast<View>(code - SDL_SCANCODE_1);
    if (view_ != previous) {
        // The front camera has a permanent source label and no caption over it.
        static constexpr const char* names[] = {"","Follow","Overhead, north up","Rear"};
        notify(names[int(view_)],view_ == View::front ? 0 : 1.2);
    }
    if (code == SDL_SCANCODE_M) {
        truth_ = !truth_;
        if (!truth_) zoom_ = std::min(zoom_,2);
    }
    if (code == SDL_SCANCODE_Z) zoom_ = zoom_ == 1 ? 2 : truth_ && zoom_ == 2 ? 8 : 1;
    if (code == SDL_SCANCODE_I) details_ = !details_;
    if (code == SDL_SCANCODE_G) {
        // An episode has one camera from start to finish.
        if (recording_) notify("End the recording to change the camera.");
        else if (lockstep()) {
            use_recorded_ = !use_recorded_;
            if (view_ != View::front) notify(use_recorded_ ? "Front camera from tape" : "Desktop front camera",1.8);
        } else {
            if (picar()) {
                options_.last_camera = options_.rendering;
                options_.rendering = int(Rendering::standard);
            } else options_.rendering = options_.last_camera;
            if (view_ != View::front) notify("Front camera: "+options_.value(16),1.8);
        }
    }
    if (code == SDL_SCANCODE_T && drive_->mode() != Mode::watch) trace_ = !trace_;
    if (driving_key(code) && code != SDL_SCANCODE_LSHIFT && code != SDL_SCANCODE_RSHIFT)
        notify(drive_->mode() == Mode::watch ? "Watching. The host drives this car." : "Replaying recorded controls.",1.8);
    if (drive_->mode() == Mode::watch) {
        if (code == SDL_SCANCODE_V) options_.adjust(10,1);
        if (code == SDL_SCANCODE_ESCAPE) running_ = false;
        return;
    }
    switch (code) {
    case SDL_SCANCODE_B:
        if (drive_->comparison()) {
            alternate_ = !alternate_;
        } else if (drive_->mode() == Mode::replay)
            notify("Change a physics or floor option before replay.");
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
            if (queued_.size() == 128) notify("Step queue full");
            else {
                feedback_.event(world().frame,"step-request",{{"controls",controls(keys())},{"camera",angles[int(view_)]}});
                queued_.push_back({keys(),view_});
                flush_steps();
            }
        }
        break;
    case SDL_SCANCODE_R: remember(); start(drive_->mode(),{},use_recorded_); break;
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

void Application::handle(const SDL_Event& event) {
    bool editing = feedback_.active();
    if (!editing) controls_.track(event);
    if (feedback_.handle(event,world().frame)) {
        if (editing != feedback_.active()) {
            clear_controls();
            if (editing) controls_.pointer = {-1,-1};
        }
        // Complete export before processing another event, including a
        // second edit, a resize or a request to leave feedback.
        if (feedback_.saving()) draw();
        return;
    }
    if (event.type == SDL_QUIT || (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE)) {
        // The first request asks about unsaved changes, and a second one ends it.
        if (editor_ && !editor_->may_quit()) {
            if (page_ == Page::run) home();
        } else running_ = false;
        return;
    }
    if (page_ == Page::edit) {
        edit_event(event);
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
        auto code = event.key.keysym.scancode;
        if (event.key.repeat && code != SDL_SCANCODE_PERIOD) return;
        if (code == SDL_SCANCODE_SPACE && drive_ && drive_->mode() == Mode::replay) code = SDL_SCANCODE_P;
        bool down = event.type == SDL_KEYDOWN;
        if (driving_key(code) && drive_ && (drive_->mode() == Mode::drive || drive_->mode() == Mode::sprint)) {
            if (keys_.at(code) != down) {
                keys_[code] = down;
                const auto held = keys();
                if (held.forward || held.reverse || held.left || held.right) {
                    driven_ = true;
                    if (sprint_ready()) drive_->pause(false);
                }
                feedback_.event(world().frame,"controls",controls(held));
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
        const bool map = holds_scene(file.get());
        try {
            if (map) edit(file.get());
            else replay_file(file.get());
        } catch (const std::exception& error) {
            std::cerr << (map ? "Opening the map failed: " : "Replay failed: ") << error.what() << '\n';
            notify(map ? "This map has mistakes. native-sim-check lists them." : "Invalid run file");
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
    if (page_ == Page::options && equipment_)
        return (selection_ >= 2 || (selection_ == 1 && picar())) ? View::front : View::follow;
    if (page_ == Page::options)
        return selection_ == 6 ? static_cast<View>(options_.angle) : View::follow;
    return view_;
}

const Tape::LockstepCapture* Application::lockstep() const {
    if (!drive_ || drive_->mode() != Mode::replay) return nullptr;
    const auto& capture = drive_->tape()->lockstep();
    return capture ? &*capture : nullptr;
}

CameraBudget Application::display_camera() const {
    if (tape_camera()) return camera_budget(lockstep()->image,rates[options_.rate]);
    return options_.camera_budget();
}

// Playback re-renders at the current pace. Only A at a recorded exposure
// with the taped camera shares the policy's sampling grid.
bool Application::exposure_step() const {
    if (!frame_ || alternate_ || !tape_camera()) return false;
    const auto& frames = lockstep()->frames;
    return std::binary_search(frames.begin(),frames.end(),frame_->step);
}

ImageSize Application::target_size() const {
    if (angle() == View::front) {
        const auto mode = display_camera().image;
        return {mode.width,mode.height};
    }
    int width = page_ == Page::run ? widths[options_.width] : 640;
    return {width,width*3/4};
}

bool Application::switching() const {
    if (!frame_) return false;
    const auto size = target_size();
    if (replacing_ || !frame_->matches(world(),angle(),size.width,size.height)) return true;
    // Feedback can open between the input event and the next update_camera().
    if (angle() != View::front) return false;
    const auto image = display_camera().image;
    const double quality = tape_camera() || photographic(image.rendering) ? image.quality : 0;
    return frame_->rendering != image.rendering || frame_->jpeg_quality != quality;
}

bool Application::changed_pose() const {
    const auto& w = world();
    const auto& p = requested_pose_;
    if (p.position.x != w.pose.position.x || p.position.z != w.pose.position.z ||
        p.direction.x != w.pose.direction.x || p.direction.z != w.pose.direction.z) return true;
    // Each step is a new exposure with its own noise, even at rest.
    if (angle() == View::front) return (tape_camera() || picar()) && requested_step_ != w.frame;
    if (angle() != View::follow && angle() != View::overhead) return false;
    const auto applied = w.applied_input();
    return requested_steering_ != applied.steering || requested_reverse_ != applied.reverse;
}

bool Application::current_image() const {
    if (page_ == Page::edit) return editor_->settled();
    return frame_ && !switching() && frame_->step == requested_step_ && !changed_pose();
}

void Application::update(double elapsed) {
    if (feedback_.active()) return;
    if (remote_rtt_us_ && !drive_) return;
    notice_seconds_ -= elapsed;
    check_export(false);
    if (page_ == Page::edit) {
        editor_->update();
        return;
    }
    if (drive_) {
        bool was_finished = drive_->finished();
        if (!queued_.empty()) flush_steps();
        else drive_->advance(elapsed,keys());
        if (drive_->finished() && !was_finished) trace_ = false;
        if (recording_ && (drive_->finished() || recording_->done() || recording_->full(world().frame)))
            end_recording();
    }
    update_camera();
}

void Application::update_camera() {
    const auto& w = world();
    const auto [width,height] = target_size();
    const bool front = angle() == View::front;
    const auto budget = display_camera();
    const auto interval = front ? budget.period_us*budget.slots : 0;
    const auto latency = front ? budget.latency_us() : 0;
    const auto rendering = front ? budget.image.rendering : Rendering::standard;
    const double quality = (photographic(rendering) || (front && tape_camera())) ? budget.image.quality : 0;
    const auto now = monotonic_us();
    const bool changed = w.configuration.map != requested_map_ || angle() != requested_view_ ||
                         w.epoch != requested_epoch_ || w.revision != requested_revision_ ||
                         width != requested_width_ || height != requested_height_ ||
                         interval != interval_us_ || latency != latency_us_ ||
                         rendering != requested_rendering_ || quality != requested_quality_;
    if (changed) {
        // Discard work, never the last complete display texture. The input
        // loop and feedback editor need not wait for the new camera.
        views_.discard();
        replacing_ = true;
        delayed_.reset();
        next_exposure_us_ = now;
    }

    // A stationary standard camera can reuse its exposure. For a new
    // exposure keep the rate slots in phase across UI jitter.
    // Never catch up with a burst or overlap modeled device occupancy.
    if (changed || (now >= next_exposure_us_ && changed_pose())) {
        views_.request(w,angle(),width,height,now+latency,rendering,quality,tape_camera());
        requested_rendering_ = rendering;
        requested_quality_ = quality;
        if (now-next_exposure_us_ >= interval) next_exposure_us_ = now;
        next_exposure_us_ = std::max(next_exposure_us_+interval,now+latency);
        interval_us_ = interval;
        latency_us_ = latency;
        requested_map_ = w.configuration.map;
        requested_epoch_ = w.epoch;
        requested_revision_ = w.revision;
        requested_pose_ = w.pose;
        auto applied = w.applied_input();
        requested_steering_ = applied.steering;
        requested_reverse_ = applied.reverse;
        requested_step_ = w.frame;
        requested_view_ = angle();
        requested_width_ = width;
        requested_height_ = height;
    }

    auto ready = views_.take();
    if (ready && !ready->matches(w,angle(),width,height)) ready.reset();
    if (ready && ready->available_us > now) {
        // The previous exposure was due before this one could start.
        // Present it first instead of repeatedly deferring a busy camera.
        ready.swap(delayed_);
    } else if (ready) delayed_.reset();
    else if (delayed_ && delayed_->available_us <= now) ready = std::exchange(delayed_,std::nullopt);
    if (!ready) return;

    if (!image_ || width != frame_->size.width || height != frame_->size.height)
        image_ = canvas_.texture(width,height,SDL_PIXELFORMAT_RGB24);
    if (SDL_UpdateTexture(image_.get(),nullptr,ready->rgb.data(),width*3) < 0)
        throw std::runtime_error(SDL_GetError());
    ready->rgb.clear();
    frame_ = std::move(ready);
    replacing_ = false;
}
}
