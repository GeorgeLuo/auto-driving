#include "lab/desktop/application.hpp"
#include "scene/asset_loader.hpp"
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
}

Json Options::fidelity() const {
    return {{"floorTexture",textures[texture]},{"raisedFloor",bool(raised)},{"startupLagMs",delays[lag]}};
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
    default: return "";
    }
}

Application::Application(SDL_Renderer* display, fs::path resources, fs::path saves,
                         std::unique_ptr<Renderer> renderer)
    : canvas_(display), views_(std::move(renderer)), resources_(std::move(resources)),
      saves_(std::move(saves)),
      assets_(std::make_shared<const AssetCatalog>(load_asset_catalog(resources_/"assets"))),
      preview_(spawn()) {}

World Application::spawn() const {
    auto config = read_json(resources_/"maps"/(std::string(courses[options_.course].file)+".json"));
    // The two bundled showcase scenes share an ID on disk. Distinguish the
    // boxes-only variant in lab exports without changing existing experiments.
    config["scenarioId"] = courses[options_.course].file;
    config["materials"]["seed"] = static_cast<unsigned>(options_.seed);
    config["fidelity"] = options_.fidelity();
    return World(config,assets_);
}

void Application::replay_file(const fs::path& path) {
    start(Mode::replay,std::make_shared<Tape>(Tape::load(path)));
}

void Application::watch(World world) {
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
    // Keep the previous run available if a dropped file fails validation.
    drive_.emplace(replay ? World(replay->configuration(),assets_) : spawn(),mode,replay);
    alternate_ = false;
    if (replay) {
        const auto& a = drive_->world().configuration.fidelity;
        if (a.floor_texture != textures[options_.texture] || a.raised_floor != bool(options_.raised) ||
            a.startup_lag_ms != delays[options_.lag])
            drive_->compare(options_.fidelity());
        last_ = std::move(replay);
    }
    keys_.fill(false);
    view_ = static_cast<View>(options_.angle);
    truth_ = false;
    trace_ = false;
    page_ = Page::run;
    flash_ = notice_seconds_ = 0;
}

void Application::home() {
    remember();
    drive_.reset();
    alternate_ = false;
    keys_.fill(false);
    selection_ = 0;
    page_ = Page::home;
    notice_seconds_ = 0;
}

void Application::activate(int delta) {
    seed_digits_ = 0;
    if (page_ == Page::home) {
        switch (selection_) {
        case 0: start(Mode::drive); break;
        case 1: start(Mode::sprint); break;
        case 2: page_ = Page::options; selection_ = 0; notice_seconds_ = 0; break;
        case 3: start(Mode::replay); break;
        }
    } else if (selection_ == options_count-1) home();
    else {
        options_.adjust(selection_,delta);
        if (selection_ <= 4) preview_ = spawn();
    }
}

void Application::notify(std::string message) {
    notice_ = std::move(message);
    notice_seconds_ = 3.5;
}

void Application::save() {
    const Tape* tape = drive_ ? drive_->tape() : last_.get();
    if (!tape || !tape->size()) { notify("NO DRIVE TO SAVE"); return; }
    try {
        if (saves_.empty()) {
            std::unique_ptr<char,decltype(&SDL_free)> pref(SDL_GetPrefPath("Automa","Chase Lab"),SDL_free);
            if (!pref) throw std::runtime_error(SDL_GetError());
            saves_ = fs::path(pref.get())/"runs";
        }
        fs::create_directories(saves_);
        auto path = saves_/("drive-"+std::to_string(monotonic_us())+".json");
        if (fs::exists(path)) throw std::runtime_error("Drive file already exists");
        tape->save(path);
        std::cout << "Saved " << path << std::endl;
        notify("SAVED  /  DRIVE-" + path.stem().string().substr(6) + ".JSON");
    } catch (const std::exception& error) {
        std::cerr << "Save failed: " << error.what() << '\n';
        notify("SAVE FAILED  /  CHECK RUNS DIRECTORY");
    }
}

Keys Application::keys() const {
    return {keys_[SDL_SCANCODE_W] || keys_[SDL_SCANCODE_UP],
            keys_[SDL_SCANCODE_S] || keys_[SDL_SCANCODE_DOWN],
            keys_[SDL_SCANCODE_A] || keys_[SDL_SCANCODE_LEFT],
            keys_[SDL_SCANCODE_D] || keys_[SDL_SCANCODE_RIGHT],
            keys_[SDL_SCANCODE_SPACE],keys_[SDL_SCANCODE_LSHIFT] || keys_[SDL_SCANCODE_RSHIFT]};
}

void Application::key(SDL_Scancode code) {
    if (page_ != Page::run) {
        if (page_ == Page::options && selection_ == 2 && code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_0) {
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
        drive_->pause(!drive_->paused());
        keys_.fill(false);
        break;
    case SDL_SCANCODE_PERIOD: drive_->single_step(keys()); break;
    case SDL_SCANCODE_R: remember(); start(drive_->mode()); break;
    case SDL_SCANCODE_K: save(); break;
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
    switch (event.type) {
    case SDL_QUIT: running_ = false; break;
    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            keys_.fill(false);
            if (drive_) drive_->pause(true);
        }
        break;
    case SDL_KEYDOWN: {
        const auto code = event.key.keysym.scancode;
        if (event.key.repeat && code != SDL_SCANCODE_PERIOD) return;
        if (drive_ && (drive_->mode() == Mode::drive || drive_->mode() == Mode::sprint))
            keys_.at(code) = true;
        key(code);
        break;
    }
    case SDL_KEYUP: keys_.at(event.key.keysym.scancode) = false; break;
    case SDL_MOUSEMOTION: click({event.motion.x,event.motion.y},false); break;
    case SDL_MOUSEBUTTONDOWN:
        if (event.button.button == SDL_BUTTON_LEFT) click({event.button.x,event.button.y},true);
        break;
    case SDL_DROPFILE: {
        std::unique_ptr<char,decltype(&SDL_free)> file(event.drop.file,SDL_free);
        if (!file || page_ != Page::home) return;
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
    if (page_ == Page::options)
        return selection_ == 6 ? static_cast<View>(options_.angle) : View::follow;
    return view_;
}

bool Application::current_image() const {
    return frame_ && frame_->matches(world(),angle()) && frame_->step == requested_step_;
}

void Application::update(double elapsed) {
    notice_seconds_ -= elapsed;
    flash_ -= elapsed;
    if (drive_) {
        bool was_finished = drive_->finished();
        drive_->advance(elapsed,keys());
        if (drive_->finished() && !was_finished) trace_ = false;
        if (metrics().in_contact) flash_ = .25;
    }
    const auto& w = world();
    int width = page_ == Page::run ? widths[options_.width] : 640;
    // A frame counter alone cannot change the image. Reuse stationary
    // views (including a delayed start and sustained contact).
    bool moved = requested_pose_.position.x != w.pose.position.x ||
                 requested_pose_.position.z != w.pose.position.z ||
                 requested_pose_.direction.x != w.pose.direction.x ||
                 requested_pose_.direction.z != w.pose.direction.z;
    bool car = angle() == View::follow || angle() == View::overhead;
    bool controls = car && (requested_steering_ != w.input.steering || requested_reverse_ != w.input.reverse);
    if (w.configuration.map != requested_map_ || moved || controls ||
        angle() != requested_view_ || width != requested_width_) {
        views_.request(w,angle(),width);
        requested_map_ = w.configuration.map;
        requested_pose_ = w.pose;
        requested_steering_ = w.input.steering;
        requested_reverse_ = w.input.reverse;
        requested_step_ = w.frame;
        requested_view_ = angle();
        requested_width_ = width;
    }
    auto result = views_.take();
    if (result && result->matches(w,angle()) && result->size.width == width) {
        if (!image_ || result->size.width != frame_->size.width)
            image_ = canvas_.texture(width,result->size.height,SDL_PIXELFORMAT_RGB24);
        if (SDL_UpdateTexture(image_.get(),nullptr,result->rgb.data(),width*3) < 0)
            throw std::runtime_error(SDL_GetError());
        result->rgb.clear();
        frame_ = std::move(result);
    }
}
}
