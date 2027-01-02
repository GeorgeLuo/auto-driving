#include "lab/desktop/application.hpp"
#include "lab/desktop/feedback_image.hpp"
#include "lab/files.hpp"
#include "server/renderers.hpp"
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Click actual controls on the logical canvas. Dismissing a menu or editing
// a report must never dispatch the covered camera, map or driving action.
void navigation(SDL_Renderer* display, const fs::path& root) {
    RecordingOutput work(fs::temp_directory_path()/new_epoch());
    Application app(display,root,work.directory(),make_renderer("software",1));
    auto click = [&](int x, int y) {
        app.draw();
        SDL_Event e{};
        e.type = SDL_MOUSEBUTTONDOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = x;
        e.button.y = y;
        app.handle(e);
    };
    auto key = [&](SDL_Scancode code, Uint16 mod = 0) {
        SDL_Event e{};
        e.type = SDL_KEYDOWN;
        e.key.keysym.scancode = code;
        e.key.keysym.mod = mod;
        app.handle(e);
    };
    click(1182,40); // Controls
    click(1020,326);
    check(!app.drive(),"Click through menu");
    key(SDL_SCANCODE_LEFT);
    key(SDL_SCANCODE_LEFT); // The smaller car in Room 06 needs more magnification.
    click(1020,462); // Options
    click(1140,110); // Car + video
    click(1235,185); // RC
    click(1020,665); // Done
    click(1020,326);
    check(app.drive() && app.world().configuration.fidelity.drive_model == "rc","Pointer option lost");
    click(1080,40); // Pause
    key(SDL_SCANCODE_SLASH);
    click(400,280); // dismiss without cycling the camera
    check(app.drive()->paused(),"Pause control");
    click(1100,700); // Ground truth
    click(1237,597);
    click(1237,597); // detail scale
    click(1150,552); // Trace
    auto report = [&] {
        click(1232,40);
        check(app.feedback_active(),"Pen trigger");
        click(1100,700); // ink, not a map toggle
        click(1080,40); // ink, not a resume
        key(SDL_SCANCODE_S,KMOD_CTRL);
        key(SDL_SCANCODE_ESCAPE);
        check(!app.feedback_active() && app.drive()->paused(),"Editor changed playback");
    };
    report();
    click(1100,700);
    report();
    bool detail = false, known = false;
    for (auto& f : fs::directory_iterator(work.directory())) {
        auto feedback = review_feedback(f.path(),app.assets());
        auto& view = feedback.at("view");
        check(feedback.at("marks") == 2 && view.at("camera") == "FOLLOW" &&
              view.at("trace") == true && view.at("controlsOpen") == false,"Menu isolation");
        const double magnification = view.at("mapMagnification");
        if (view.at("floor") == "ground-truth")
            detail = view.at("zoom") == 8 && std::abs(magnification*.046/.26 - 8) < 1e-10;
        if (view.at("floor") == "known") known = view.at("zoom") == 2 && magnification == 2;
    }
    check(detail && known,"Clearance detail escaped the truth layer");
    key(SDL_SCANCODE_F1);
    key(SDL_SCANCODE_ESCAPE);
    check(app.drive(),"Escape left drive under Controls");
    key(SDL_SCANCODE_ESCAPE);
    check(!app.drive() && app.running(),"Return to menu");
}

// The readouts sit over spectator views and beside the front camera. Its
// raster is evidence, so no state of the drive may draw on it.
void readouts(SDL_Renderer* display, const fs::path& root) {
    RecordingOutput work(fs::temp_directory_path()/new_epoch());
    Application app(display,root,work.directory(),make_renderer("software",1));
    auto key = [&](SDL_Scancode code, Uint32 type = SDL_KEYDOWN, Uint16 mod = 0) {
        SDL_Event e{};
        e.type = type;
        e.key.keysym.scancode = code;
        e.key.keysym.mod = mod;
        app.handle(e);
    };
    auto click = [&](int x, int y) {
        app.draw();
        SDL_Event e{};
        e.type = SDL_MOUSEBUTTONDOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = x;
        e.button.y = y;
        app.handle(e);
    };
    auto show = [&] {
        for (int i=0;i<10000 && !app.current_image();++i) {
            app.update(0);
            SDL_Delay(1);
        }
        check(app.current_image(),"Image timeout");
        app.draw();
        return feedback_pixels(display);
    };
    // The 1024 x 768 frame at (16,16) and the column at its right, on an
    // 800 x 534 output with 17 rows of letterbox.
    auto crop = [](const DecodedImage& image, int x, int y, int w, int h) {
        std::vector<unsigned char> result;
        for (int j=y;j<y+h;++j) {
            auto row = image.rgb.begin()+3*(j*image.size.width+x);
            result.insert(result.end(),row,row+3*w);
        }
        return result;
    };
    auto raster = [&](const DecodedImage& image) { return crop(image,10,27,640,480); };
    auto column = [&](const DecodedImage& image) { return crop(image,660,29,125,478); };

    click(1236,162); // next course
    check(app.world().configuration.document.at("scenarioId") == "chaser-depth-obstacles","Course arrow");
    click(1196,162);
    check(app.world().configuration.document.at("scenarioId") == "switchyard","Previous course");
    key(SDL_SCANCODE_RETURN);
    key(SDL_SCANCODE_1);
    key(SDL_SCANCODE_W);
    for (int i=0;i<130;++i) app.update(1./60);
    check(app.world().last_step.contact_limited,"Expected contact with the barrier");
    const auto touching = show();
    key(SDL_SCANCODE_W,SDL_KEYUP);
    key(SDL_SCANCODE_P);
    const auto paused = show();
    key(SDL_SCANCODE_M);
    const auto truth = show();
    check(raster(paused) == raster(touching) && raster(truth) == raster(touching),"Readout over the camera raster");
    key(SDL_SCANCODE_G);
    const auto picar = show();
    key(SDL_SCANCODE_G);
    check(raster(picar) != raster(truth) && raster(show()) == raster(truth),"Camera rendering toggle");
    check(column(paused) != column(touching) && column(truth) != column(paused),"Missing contact, pause or truth state");

    // A prompt's actions take the pointer. A click on its text stops there.
    // The image around it still changes the camera.
    const auto frame = app.world().frame;
    click(1100,453);
    check(app.world().frame == frame+1 && app.drive()->paused(),"Next step by pointer");
    key(SDL_SCANCODE_2);
    show(); // Click the follow prompt after it replaces the front layout.
    click(470,762);
    key(SDL_SCANCODE_F2);
    key(SDL_SCANCODE_S,SDL_KEYDOWN,KMOD_CTRL);
    key(SDL_SCANCODE_F2);
    auto view = review_feedback(fs::directory_iterator(work.directory())->path(),app.assets()).at("view");
    check(view.at("camera") == "FOLLOW" && view.at("floor") == "ground-truth" && view.at("paused") == true,
          "Click on a readout changed the view");
    click(300,400);
    key(SDL_SCANCODE_1);
    show();
    click(1100,487);
    check(!app.drive()->paused(),"Resume by pointer");

    // The contact strip sits in the margin above the sensor. A tap of
    // reverse should clear it on the separating tick, even inside the
    // brief hold that keeps it legible while stationary between presses.
    auto strip = [&](const DecodedImage& image) { return crop(image,10,17,640,10); };
    key(SDL_SCANCODE_S);
    app.update(1./60);
    key(SDL_SCANCODE_S,SDL_KEYUP);
    check(app.world().last_step.signed_distance < 0,"Failed to reverse");
    const auto free = show();
    check(strip(touching) == strip(paused) && strip(free) != strip(touching),
          "Contact indicator stayed on after backing away");

    // A replay ignores driving keys. Space holds it, as in the inspector.
    key(SDL_SCANCODE_L);
    app.update(1./60);
    key(SDL_SCANCODE_SPACE);
    check(app.drive()->mode() == Mode::replay && app.drive()->paused(),"Replay pause");
    key(SDL_SCANCODE_SPACE);
    check(!app.drive()->paused(),"Replay resume");

    // A sprint's 45 seconds start with the first driving input.
    key(SDL_SCANCODE_ESCAPE);
    key(SDL_SCANCODE_S);
    key(SDL_SCANCODE_RETURN);
    for (int i=0;i<30;++i) app.update(1./60);
    check(app.drive()->mode() == Mode::sprint && app.world().frame == 0,"Sprint clock started early");
    key(SDL_SCANCODE_LSHIFT);
    app.update(1./60);
    check(app.world().frame == 0,"Precision key started the sprint");
    key(SDL_SCANCODE_W);
    app.update(1./60);
    check(app.world().frame == 1 && app.world().input.forward,"Sprint start lost its first input");
}

// Hold exactly one frame in flight. Navigation, simulation and feedback
// should all keep working while the renderer waits behind this gate.
class SlowView final : public Renderer {
public:
    std::string_view id() const override { return "test"; }
    LinearRgbImage render(const std::shared_ptr<const Map>&, const CameraPose&, ImageSize size) const override {
        return {size,std::vector<double>(size.width*size.height*3,180)};
    }
    std::optional<LinearRgbImage> render_preview(const std::shared_ptr<const Map>& scene, const CameraPose& camera,
                                                ImageSize size, const std::atomic_bool& obsolete) const override {
        std::unique_lock<std::mutex> lock(mutex);
        if (hold) {
            waiting = true;
            ready.notify_all();
            if (!ready.wait_for(lock,std::chrono::seconds(10),[&]{ return !hold; }))
                throw std::runtime_error("Display was blocked by the renderer");
            discarded = obsolete.load();
        }
        return render(scene,camera,size); // A backend may finish anyway.
    }
    mutable std::mutex mutex;
    mutable std::condition_variable ready;
    mutable bool waiting = false, discarded = false;
    bool hold = false;
};

void transitions(SDL_Renderer* display, const fs::path& root) {
    RecordingOutput work(fs::temp_directory_path()/new_epoch());
    auto renderer = std::make_unique<SlowView>();
    auto& gate = *renderer;
    Application app(display,root,work.directory(),std::move(renderer));
    auto key = [&](SDL_Scancode code, Uint16 mod = 0) {
        SDL_Event e{};
        e.type = SDL_KEYDOWN;
        e.key.keysym.scancode = code;
        e.key.keysym.mod = mod;
        app.handle(e);
    };
    auto show = [&] {
        auto limit = monotonic_us()+10000000;
        do {
            app.update(0);
            if (app.current_image()) { app.draw(); return; }
            SDL_Delay(1);
        } while (monotonic_us()<limit);
        throw std::runtime_error("Camera did not catch up");
    };
    auto save = [&] {
        key(SDL_SCANCODE_F2);
        key(SDL_SCANCODE_S,KMOD_CTRL);
        key(SDL_SCANCODE_ESCAPE);
        for (const auto& dir : fs::directory_iterator(work.directory())) {
            auto report = review_feedback(dir.path(),app.assets());
            check(report.at("state").at("verified")==true,"Unverified transition drive");
            fs::remove_all(dir.path());
            return report;
        }
        throw std::runtime_error("Missing transition feedback");
    };

    key(SDL_SCANCODE_RETURN);
    key(SDL_SCANCODE_P);
    key(SDL_SCANCODE_W);
    key(SDL_SCANCODE_PERIOD);
    show();
    const auto pose = app.world().pose;
    const auto first = feedback_pixels(display);
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.hold = true;
    }
    key(SDL_SCANCODE_1);
    app.update(0);
    {
        std::unique_lock<std::mutex> lock(gate.mutex);
        check(gate.ready.wait_for(lock,std::chrono::seconds(5),[&]{ return gate.waiting; }),"No front request");
    }
    key(SDL_SCANCODE_PERIOD);
    app.update(0);
    app.draw();
    check(!app.current_image() && app.world().frame==2,"Delayed view stopped stepping");
    const auto next = feedback_pixels(display);
    const auto center = 3*(first.size.width*first.size.height/2+first.size.width/2);
    check(first.rgb[center] > 100 && first.rgb[center]==next.rgb[center],"Blanked during view change");
    auto report = save();
    const auto& view = report.at("view");
    const auto& prior = view.at("image");
    check(view.at("camera")=="FRONT" && prior.at("camera")=="FOLLOW" &&
          prior.at("source")=="ground-truth" && prior.at("transition")==true && prior.at("current")==false &&
          prior.at("frame")==1 && prior.at("pose")==vehicle_pose_json(pose) &&
          prior.at("simulationTimeSeconds")==1./60,"Feedback mislabeled a spectator as a camera exposure");

    key(SDL_SCANCODE_3);
    app.update(0);
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.hold = false;
        gate.ready.notify_all();
    }
    show();
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        check(gate.discarded,"Superseded front render kept running");
    }
    key(SDL_SCANCODE_1);
    show();
    key(SDL_SCANCODE_PERIOD); // editing cleared W, the camera is stationary
    app.update(0);
    auto held = save().at("view").at("image");
    check(held.at("held")==true && held.at("current")==true && held.at("transition")==false &&
          held.at("source")=="camera-rgb" && held.at("frame")==2 && app.world().frame==3,
          "Held image became a new exposure");
    key(SDL_SCANCODE_R); // Feedback in the same event batch, before another update.
    auto reset = save().at("view");
    check(app.world().frame==0 && reset.at("image").at("epoch")!=reset.at("epoch") &&
          reset.at("image").at("transition")==true && reset.at("image").at("frame")==2,
          "Restart attributed old pixels to the new drive");

    key(SDL_SCANCODE_P);
    key(SDL_SCANCODE_1);
    key(SDL_SCANCODE_G);
    show();
    key(SDL_SCANCODE_PERIOD);
    show();
    const auto exposed = save().at("view").at("image");
    check(exposed.at("rendering")=="picar" && exposed.at("jpegQuality")==.8 &&
          exposed.at("held")==false && exposed.at("frame")==app.world().frame,
          "Stationary PiCar exposure or quality missing");
    key(SDL_SCANCODE_G); // switch before the next image arrives
    const auto changed = save().at("view");
    check(changed.at("rendering")=="standard" && changed.at("image").at("rendering")=="picar" &&
          changed.at("image").at("transition")==true,"Feedback relabeled an earlier PiCar picture");

    key(SDL_SCANCODE_ESCAPE);
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RETURN);
    key(SDL_SCANCODE_TAB);
    key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_DOWN); key(SDL_SCANCODE_RIGHT); // PiCar
    for (int i=0;i<5;++i) key(SDL_SCANCODE_DOWN);
    show();
    key(SDL_SCANCODE_LEFT); // JPEG quality and feedback in the same event batch
    const auto preview = save().at("view");
    check(preview.at("options").at("camera").at("quality")==.75 &&
          preview.at("image").at("jpegQuality")==.8 && preview.at("image").at("transition")==true,
          "Changing JPEG quality hid an in-flight preview change");
    show();
    check(save().at("view").at("image").at("jpegQuality")==.75,"New preview JPEG quality missing");

    // Compare a policy tape with the desktop camera. A paused step between
    // observations must never be labelled as an exposure on the tape.
    World source(app.world().configuration.document,app.assets());
    Tape tape(source.configuration.document,{160,90,.67,Device::native,Rendering::picar_v1},true);
    for (int i=0;i<3;++i) {
        if (i != 1) tape.record_exposure();
        source.step();
        tape.append(source);
    }
    const auto file = work.directory()/"agent.json";
    tape.save(file);
    app.replay_file(file);
    fs::remove(file);
    key(SDL_SCANCODE_P);
    key(SDL_SCANCODE_1);
    show();
    auto front = [&] { return save().at("view").at("image"); };
    const auto initial = front();
    check(initial.at("tapeCamera") == true && initial.at("exposureStep") == true && initial.at("frame") == 0 &&
          initial.at("width") == 160 && initial.at("height") == 90 && initial.at("jpegQuality") == .67 &&
          initial.at("rendering") == "picar-v1","Replay lost the policy camera");
    key(SDL_SCANCODE_PERIOD);
    show();
    const auto between = front();
    check(between.at("exposureStep") == false && between.at("frame") == 1,"Intervening preview became an exposure");
    key(SDL_SCANCODE_PERIOD);
    show();
    const auto again = front();
    check(again.at("exposureStep") == true && again.at("frame") == 2,"Missing exposure after a stationary step");
    key(SDL_SCANCODE_G);
    show();
    const auto local = front();
    check(local.at("exposureStep") == false && local.at("tapeCamera") == false &&
          local.at("jpegQuality") == .75 && local.at("width") == 320,"Replay changed the selected desktop camera");
    key(SDL_SCANCODE_G);
    show();
    check(front() == again,"Cannot return to the recorded exposure");
    key(SDL_SCANCODE_PERIOD);
    show();
    check(app.drive()->verified() && front().at("exposureStep") == false,"Final preview or replay verification");
}

void exercise(SDL_Renderer* display, const fs::path& root) {
    RecordingOutput work(fs::temp_directory_path()/new_epoch());
    Application app(display,root,work.directory(),make_renderer("software",1));
    auto key = [&](SDL_Scancode code, Uint16 mod = 0) {
        SDL_Event e{};
        e.key.type = SDL_KEYDOWN;
        e.key.keysym.scancode = code;
        e.key.keysym.mod = mod;
        app.handle(e);
    };

    // A live drive, including catch-up ticks. Keep held controls across
    // entry so the test can detect either an editor pause or a stuck key.
    key(SDL_SCANCODE_RETURN);
    key(SDL_SCANCODE_W);
    key(SDL_SCANCODE_A);
    for (int i=0;i<80;++i) app.update(1);
    for (int i=0;i<540;++i) key(SDL_SCANCODE_M);
    check(app.world().frame == 640 && app.world().playing,"Catch-up count");
    auto before = app.world().native_state(), input = app.world().input_json();
    key(SDL_SCANCODE_F2);
    key(SDL_SCANCODE_R);
    key(SDL_SCANCODE_W);
    key(SDL_SCANCODE_P);
    key(SDL_SCANCODE_PERIOD);
    key(SDL_SCANCODE_M);
    key(SDL_SCANCODE_K);
    app.update(5);
    key(SDL_SCANCODE_S,KMOD_CTRL);
    check(app.feedback_active() && app.world().native_state() == before &&
          app.world().input_json() == input,"Editing changed a live drive");

    auto it = fs::directory_iterator(work.directory());
    check(it != fs::directory_iterator(),"Missing feedback");
    const auto path = it->path();
    check(++it == fs::directory_iterator(),"Editor wrote another file");
    auto summary = review_feedback(path,app.assets());
    check(summary.at("view").at("floor") == "known" && summary.at("state").at("verified") == true &&
          summary.at("state").at("playing") == true && summary.at("samplesVerified") == 600 &&
          summary.at("events") == 1112,"Incorrect feedback verification");

    key(SDL_SCANCODE_F2);
    app.update(1./60);
    check(!app.feedback_active() && !app.world().input.forward && !app.world().input.reverse &&
          app.world().frame == 641,"Live controls not released");
    key(SDL_SCANCODE_S);
    app.update(1./60);
    check(app.world().input.reverse,"Controls not restored");

    key(SDL_SCANCODE_P);
    key(SDL_SCANCODE_F2);
    key(SDL_SCANCODE_PERIOD);
    key(SDL_SCANCODE_F2);
    key(SDL_SCANCODE_W);
    SDL_Event repeat{};
    repeat.key.type = SDL_KEYDOWN;
    repeat.key.keysym.scancode = SDL_SCANCODE_PERIOD;
    repeat.key.repeat = 1;
    app.handle(repeat);
    check(app.world().frame == 642,"Editor repeat escaped into driving");
    key(SDL_SCANCODE_PERIOD);
    key(SDL_SCANCODE_A);
    app.handle(repeat);
    check(app.world().frame == 644,"Ordinary step repeat was blocked");

    auto doc = read_json(path/"report.json");
    auto& history = doc.at("timeline");
    const auto& rows = history.at("entries");
    check(history.at("omittedSamples") == 40 && history.at("omittedInteractions") > 0 &&
          rows.front().at("frame") == 41 && rows.back().at("frame") == 640 &&
          rows.back().at("sessionUs") == doc.at("capture").at("sessionUs"),"History bounds");
    // Refresh the accidental-edit check. Replay and alignment must still
    // reject an incorrect applied command or a fabricated ordering.
    auto reject = [&](Json altered) {
        altered.erase("reportFnv32");
        altered["reportFnv32"] = recording_checksum(altered.dump());
        write_recording_file(path/"report.json",altered.dump());
        try { review_feedback(path,app.assets()); }
        catch (const std::invalid_argument&) { return; }
        throw std::runtime_error("Invalid history was accepted");
    };
    auto wrong = doc;
    wrong["timeline"]["entries"][0]["applied"]["steering"] = .25;
    reject(wrong);
    wrong = doc;
    wrong["timeline"]["entries"][1]["id"] = rows.front().at("id");
    reject(wrong);
    wrong = doc;
    wrong["capture"]["frame"] = 641;
    reject(wrong);
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 2,"Pass the native resource directory");
        if (SDL_Init(SDL_INIT_EVENTS) < 0) throw std::runtime_error(SDL_GetError());
        {
            std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)> screen(
                SDL_CreateRGBSurfaceWithFormat(0,800,534,32,SDL_PIXELFORMAT_RGBA32),SDL_FreeSurface);
            check(bool(screen),"Missing screen");
            std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> display(
                SDL_CreateSoftwareRenderer(screen.get()),SDL_DestroyRenderer);
            check(bool(display),"Missing renderer");
            exercise(display.get(),argv[1]);
            navigation(display.get(),argv[1]);
            readouts(display.get(),argv[1]);
            transitions(display.get(),argv[1]);
        }
        SDL_Quit();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
