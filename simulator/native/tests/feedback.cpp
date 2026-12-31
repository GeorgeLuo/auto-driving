#include "lab/desktop/application.hpp"
#include "lab/files.hpp"
#include "server/renderers.hpp"
#include <iostream>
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
    click(1110,40); // Controls
    click(1020,326);
    check(!app.drive(),"Click through menu");
    click(1020,462); // Options
    click(1140,110); // Car + video
    click(1235,185); // RC
    click(1020,642); // Done
    click(1020,326);
    check(app.drive() && app.world().configuration.fidelity.drive_model == "rc","Pointer option lost");
    click(1230,135); // Pause
    key(SDL_SCANCODE_SLASH);
    click(400,280); // dismiss without cycling the camera
    check(app.drive()->paused(),"Pause control");
    click(1100,400); // Ground truth
    click(1220,518);
    click(1220,518); // detail scale
    click(1100,761); // Trace
    auto report = [&] {
        click(1232,40);
        check(app.feedback_active(),"Pen trigger");
        click(1100,400); // ink, not a map toggle
        click(1230,135); // ink, not a resume
        key(SDL_SCANCODE_S,KMOD_CTRL);
        key(SDL_SCANCODE_ESCAPE);
        check(!app.feedback_active() && app.drive()->paused(),"Editor changed playback");
    };
    report();
    click(1100,400);
    report();
    bool detail = false, known = false;
    for (auto& f : fs::directory_iterator(work.directory())) {
        auto feedback = review_feedback(f.path(),app.assets());
        auto& view = feedback.at("view");
        check(feedback.at("marks") == 2 && view.at("camera") == "FOLLOW" &&
              view.at("trace") == true && view.at("controlsOpen") == false,"Menu isolation");
        if (view.at("floor") == "ground-truth") detail = view.at("zoom") == 8;
        if (view.at("floor") == "known") known = view.at("zoom") == 2;
    }
    check(detail && known,"Clearance detail escaped the truth layer");
    key(SDL_SCANCODE_F1);
    key(SDL_SCANCODE_ESCAPE);
    check(app.drive(),"Escape left drive under Controls");
    key(SDL_SCANCODE_ESCAPE);
    check(!app.drive() && app.running(),"Return to menu");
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
        }
        SDL_Quit();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
