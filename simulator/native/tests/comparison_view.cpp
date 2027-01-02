// The comparison testbench, driven by events on a software screen. Every
// picture is held against the one that the simulator delivered to the policy.
#include "lab/comparison_report.hpp"
#include "lab/desktop/comparison_view.hpp"
#include "lab/desktop/feedback_image.hpp"
#include "lab/images.hpp"
#include "policy_runs.hpp"
#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <random>
#include <stdexcept>

namespace {
using namespace policy_runs;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

class Bench {
public:
    ComparisonView view;
    Bench(SDL_Renderer* display, const fs::path& directory, const fs::path& saves, Assets assets,
          std::unique_ptr<Renderer> renderer = make_renderer("software",1))
        : view(display,directory,saves,std::move(assets),std::move(renderer)) {}

    void key(SDL_Scancode code, Uint16 mod = 0) {
        SDL_Event e{};
        e.type = SDL_KEYDOWN;
        e.key.keysym.scancode = code;
        e.key.keysym.mod = mod;
        view.handle(e);
    }
    void pointer(Uint32 type, int x, int y, int clicks = 1) {
        SDL_Event e{};
        e.type = type;
        if (type == SDL_MOUSEMOTION) e.motion.x = x, e.motion.y = y;
        else {
            e.button.button = SDL_BUTTON_LEFT;
            e.button.clicks = Uint8(clicks);
            e.button.x = x;
            e.button.y = y;
        }
        view.handle(e);
    }
    void click(int x, int y, int clicks = 1) {
        view.draw(); // pointer targets come from the last drawing
        pointer(SDL_MOUSEBUTTONDOWN,x,y,clicks);
        pointer(SDL_MOUSEBUTTONUP,x,y);
    }
    // Update like the event loop until nothing is on its way any more.
    Json shown() {
        const auto limit = monotonic_us()+20000000;
        while (monotonic_us() < limit) {
            view.update();
            if (view.changed()) view.draw();
            else if (view.settled() && !view.busy()) return view.describe();
            else SDL_Delay(1);
        }
        throw std::runtime_error("The page did not settle: "+view.describe().dump());
    }
    std::size_t at() { return view.describe().at("frame").get<std::size_t>(); }
};

Json picture(const Json& view, const char* side) { return view.at(side).at("image"); }

std::map<std::string,std::uint32_t> tree(const fs::path& root) {
    std::map<std::string,std::uint32_t> files;
    for (const auto& file : fs::recursive_directory_iterator(root))
        if (file.is_regular_file()) files[file.path().string()] = recording_checksum(read_recording_file<std::string>(file.path(),1<<26));
    return files;
}

// Old pictures make room for new ones, unless they are still in use.
void memory() {
    constexpr std::size_t size = 1024*1024, room = Pictures::max_bytes/size;
    Pictures pictures;
    for (std::size_t i=0;i<2*room;++i) {
        pictures.add({0,0,0,i},std::vector<unsigned char>(size,static_cast<unsigned char>(i)));
        check(bool(pictures.find({0,0,0,0})),"A picture in use was dropped");
    }
    std::size_t kept = 0;
    for (std::size_t i=0;i<2*room;++i) if (const auto pixels = pictures.find({0,0,0,i})) kept += pixels->at(0) == static_cast<unsigned char>(i);
    check(kept == room && !pictures.find({0,0,0,1}) && pictures.find({0,0,0,2*room-1}) && !pictures.find({0,0,1,0}),
          "Pictures in memory: "+std::to_string(kept));
}

// Two cases that only differ in light, which PiCar pictures show. Their noise
// also tells any two steps apart, even if the car stands still.
void add_cases(Comparison& made, int repeats = 1) {
    for (const auto& [light,lux] : {std::pair{"day",300},std::pair{"dusk",40}}) {
        const auto id = std::string("room,light=")+light;
        made.start(id,"room",{{"light",light}},room(lux));
        for (int repeat=1;repeat<=repeats;++repeat) {
            made.drive(id,"straight",repeat,ahead);
            made.drive(id,"around",repeat,[](std::size_t i) { return i < 3 ? 0 : around(i); });
        }
    }
}

void identity(SDL_Renderer* display, const Assets& assets, const Camera& renderer, const fs::path& saves) {
    const ImageRequest image{80,60,.7,Device::native,Rendering::picar};
    Comparison made(assets,renderer,1,{"straight","around"},1,image);
    add_cases(made);
    made.write();
    const auto before = tree(made.directory.path);
    Bench bench(display,made.directory.path,saves,assets);
    bench.shown();
    bench.key(SDL_SCANCODE_RETURN);
    constexpr std::size_t steps = Comparison::steps, end = Comparison::decisions*steps;
    const auto verify = [&](const Json& view) {
        const auto position = view.at("frame").get<std::size_t>();
        const auto number = std::min(position/steps,Comparison::decisions-1);
        for (const char* side : {"left","right"}) {
            const auto& seen = made.delivered.at("tapes/"+view.at("case").get<std::string>()+"/"+view.at(side).at("policy").get<std::string>()+"-1.json");
            const auto shown = picture(view,side);
            check(shown.at("current") == true && shown.at("received") == true && shown.at("step") == number*steps &&
                  shown.at("rgbFnv32") == recording_checksum(seen.at(number)) && shown.at("startImageMatchesRecord") == true,
                  "Another picture than the policy got at step "+std::to_string(position)+" on the "+side+": "+shown.dump());
        }
    };
    auto view = bench.shown();
    check(view.at("page") == "comparison" && view.at("frame") == 3*steps+1,"A case opens at its first different command: "+view.dump());
    verify(view);
    check(view.at("sameImages") == true && view.at("sameCommands") == false,"Both policies had the same pictures until then");
    bench.key(SDL_SCANCODE_LEFT);
    check(bench.shown().at("sameCommands") == true,"The step before the first difference");
    bench.key(SDL_SCANCODE_HOME);
    for (std::size_t i=0;i<Comparison::decisions;++i) {
        view = bench.shown();
        check(view.at("frame") == i*steps && view.at("sameImages") == (i < 4),"One image further");
        verify(view);
        bench.key(SDL_SCANCODE_PAGEDOWN);
    }
    check(bench.at() == end,"The last image is held until the end");
    // Seek back and forth by every route, and change the case in between.
    std::mt19937 random(3);
    for (int i=0;i<40;++i) {
        const auto position = random()%(end+1);
        switch (random()%5) {
        case 0: bench.key(i%2 ? SDL_SCANCODE_UP : SDL_SCANCODE_DOWN); break;
        case 1: bench.key(SDL_SCANCODE_RIGHT); break;
        case 2: bench.key(SDL_SCANCODE_PAGEUP); break;
        default:
            bench.click(344+int(std::lround(908.*double(position)/end)),700);
            check(bench.at() == position,"Position under the pointer");
        }
        if (i%3) verify(bench.shown()); // or go on before the pictures arrive
    }
    verify(bench.shown());

    // Between two images the other mode shows what the camera would see now,
    // and says that no policy ever got it.
    bench.key(SDL_SCANCODE_HOME);
    bench.key(SDL_SCANCODE_V);
    for (std::size_t i=0;i<2*steps;++i) {
        view = bench.shown();
        World world(room(view.at("case") == "room,light=day" ? 300 : 40),assets);
        const auto tape = Tape::load(made.directory.path/("tapes/"+view.at("case").get<std::string>()+"/around-1.json"));
        for (std::size_t step=0;step<i;++step) {
            world.input = tape.input_at(step);
            world.step();
        }
        const auto expected = decode_jpeg(render_jpeg(world,*renderer,image),{image.width,image.height});
        const auto shown = picture(view,"right");
        check(shown.at("step") == i && shown.at("received") == (i%steps == 0) && shown.at("rgbFnv32") == recording_checksum(expected),
              "Preview at step "+std::to_string(i)+": "+shown.dump());
        bench.key(SDL_SCANCODE_RIGHT);
    }
    bench.key(SDL_SCANCODE_V);
    verify(bench.shown());
    check(tree(made.directory.path) == before,"The comparison directory changed");

    // A record with another digest exposes a build that draws other pictures.
    auto record = made.record;
    for (auto& run : record["runs"]) run["firstImageSha256"] = marker("another build");
    made.write(record);
    Bench doubtful(display,made.directory.path,saves,assets);
    doubtful.shown();
    doubtful.key(SDL_SCANCODE_RETURN);
    check(picture(doubtful.shown(),"left").at("startImageMatchesRecord") == false,"A start image that differs from the record");
}

// Holds a render until it is released or superseded.
class Gate final : public Renderer {
public:
    std::string_view id() const override { return "gate"; }
    LinearRgbImage render(const std::shared_ptr<const Map>& scene, const CameraPose& camera, ImageSize size) const override {
        return real->render(scene,camera,size);
    }
    std::optional<LinearRgbImage> render_preview(const std::shared_ptr<const Map>& scene, const CameraPose& camera,
                                                ImageSize size, const std::atomic_bool& obsolete) const override {
        std::unique_lock<std::mutex> lock(mutex);
        while (hold && !obsolete) {
            waiting = true;
            ready.notify_all();
            ready.wait_for(lock,std::chrono::milliseconds(1));
        }
        if (obsolete) return std::nullopt;
        return real->render_preview(scene,camera,size,obsolete);
    }
    void set(bool on) const {
        std::lock_guard<std::mutex> lock(mutex);
        hold = on;
        waiting = false;
        ready.notify_all();
    }
    void await() const {
        std::unique_lock<std::mutex> lock(mutex);
        check(ready.wait_for(lock,std::chrono::seconds(5),[&] { return waiting; }),"No picture was requested");
    }
    const std::unique_ptr<Renderer> real = make_renderer("software",1);
    mutable std::mutex mutex;
    mutable std::condition_variable ready;
    mutable bool hold = false, waiting = false;
};

void waiting(SDL_Renderer* display, const Assets& assets, const Camera& renderer, const fs::path& saves) {
    Comparison made(assets,renderer,1,{"straight","around"});
    add_cases(made);
    made.write();
    auto owned = std::make_unique<Gate>();
    const auto& gate = *owned;
    auto bench = std::make_unique<Bench>(display,made.directory.path,saves,assets,std::move(owned));
    bench->shown();
    bench->key(SDL_SCANCODE_RETURN);
    const auto first = bench->shown();
    const auto go_on = [&] {
        for (int i=0;i<20;++i) {
            bench->view.update();
            bench->view.draw();
            SDL_Delay(1);
        }
        return bench->view.describe();
    };
    gate.set(true);
    bench->key(SDL_SCANCODE_END);
    bench->view.update();
    gate.await();
    auto view = go_on();
    check(view.at("frame") == 48 && !bench->view.settled() && bench->view.busy() && picture(view,"left").at("current") == false &&
          picture(view,"left").at("step") == picture(first,"left").at("step") && picture(view,"left").at("rgbFnv32") == picture(first,"left").at("rgbFnv32"),
          "A picture that is on its way must not change the name of the old one: "+view.dump());

    // Feedback keeps the page exactly as it was and says so.
    bench->key(SDL_SCANCODE_F2);
    bench->key(SDL_SCANCODE_S,KMOD_CTRL);
    bench->key(SDL_SCANCODE_F2);
    for (const auto& file : fs::directory_iterator(saves)) {
        const auto report = review_feedback(file.path(),assets);
        check(report.at("state").at("verified") == true && picture(report.at("view"),"left").at("current") == false &&
              report.at("state").at("left").at("imageStep") == 44 && report.at("state").at("frame") == 48,"Feedback with a picture on its way");
        fs::remove_all(file.path());
    }

    // Playback waits. Only the images up to step 16 exist so far, so it can
    // never show step 20.
    bench->key(SDL_SCANCODE_D);
    bench->key(SDL_SCANCODE_SPACE);
    const auto now = monotonic_us();
    for (int i=0;i<10;++i) {
        bench->view.update(now+40000+std::uint64_t(i)*100000);
        bench->view.draw();
        view = bench->view.describe();
        check(view.at("frame") < 20 && view.at("playing") == true && picture(view,"left").at("current") == true &&
              picture(view,"right").at("current") == true,"Playback ran ahead of its pictures: "+view.dump());
    }
    check(view.at("frame") > 12,"Playback did not begin");

    // Another case starts without the pictures of this one.
    bench->key(SDL_SCANCODE_DOWN);
    view = go_on();
    check(view.at("case") != first.at("case") && picture(view,"left").is_null() && picture(view,"right").is_null(),"A picture of another case");
    gate.set(false);
    view = bench->shown();
    const auto& seen = made.delivered.at("tapes/"+view.at("case").get<std::string>()+"/around-1.json");
    check(picture(view,"right").at("rgbFnv32") == recording_checksum(seen.at(picture(view,"right").at("step").get<std::size_t>()/4)),"Picture after the wait");

    // Close during a render.
    gate.set(true);
    bench->key(SDL_SCANCODE_HOME);
    bench->key(SDL_SCANCODE_END);
    bench->key(SDL_SCANCODE_V);
    bench->key(SDL_SCANCODE_LEFT);
    bench->view.update();
    gate.await();
    const auto closing = monotonic_us();
    bench.reset();
    check(monotonic_us()-closing < 2000000,"Closing waited for a picture");
}

std::vector<unsigned char> crop(const DecodedImage& image, int x, int y, int w, int h) {
    std::vector<unsigned char> result;
    for (int j=y;j<y+h;++j) {
        const auto row = image.rgb.begin()+3*(j*image.size.width+x);
        result.insert(result.end(),row,row+3*w);
    }
    return result;
}

void controls(SDL_Renderer* display, const Assets& assets, const Camera& renderer, const fs::path& saves) {
    Comparison made(assets,renderer,2,{"straight","around","twin","unsteady"});
    const std::pair<const char*,Comparison::Steering> ways[] = {{"a",ahead},{"b",around},{"c",[](std::size_t i) { return i < 10 ? 0 : .1; }}};
    for (const auto& [name,steering] : ways) {
        const auto id = std::string("room,way=")+name;
        made.start(id,"room",{{"way",name}},room());
        for (int repeat : {1,2}) {
            made.drive(id,"straight",repeat,ahead);
            made.drive(id,"around",repeat,steering);
            made.drive(id,"twin",repeat,ahead);
            made.drive(id,"unsteady",repeat,[repeat=repeat](std::size_t i) { return i < 7 || repeat == 1 ? 0 : -.2; });
        }
    }
    const auto runs = made.read();
    Bench bench(display,made.directory.path,saves,assets);
    auto view = bench.shown();
    const auto entry = [&] { return bench.view.describe().at("case").get<std::string>(); };
    check(view.at("page") == "comparison-cases" && view.at("case") == "room,way=b" && view.at("left").at("policy") == "straight" &&
          view.at("right").at("policy") == "around","The widest change of the outcome comes first: "+view.dump());
    bench.key(SDL_SCANCODE_DOWN);
    check(entry() == "room,way=c","Next case");
    bench.key(SDL_SCANCODE_END);
    check(entry() == "room,way=a","Last case");
    bench.key(SDL_SCANCODE_O);
    bench.key(SDL_SCANCODE_HOME);
    check(entry() == "room,way=a" && bench.view.describe().at("order") == "check","Order of the check");
    bench.key(SDL_SCANCODE_RIGHT);
    check(bench.view.describe().at("filter") == "contact" && entry() == "room,way=b","Cases in which only one has contact");
    bench.key(SDL_SCANCODE_RIGHT);
    bench.key(SDL_SCANCODE_RIGHT);
    check(bench.view.describe().at("filter") == "same" && entry() == "room,way=a","Cases with the same commands");
    bench.key(SDL_SCANCODE_RIGHT);
    check(bench.view.describe().at("filter") == "all","Empty kinds are skipped");
    bench.key(SDL_SCANCODE_TAB);
    bench.key(SDL_SCANCODE_RIGHT);
    check(bench.view.describe().at("right").at("policy") == "twin" && bench.view.describe().at("filter") == "same","Another pair has other kinds");
    for (int i=0;i<5;++i) bench.key(SDL_SCANCODE_TAB);
    bench.key(SDL_SCANCODE_LEFT);
    while (bench.view.describe().at("filter") != "all") bench.key(SDL_SCANCODE_LEFT);
    bench.click(100,206+34+10); // the second row
    check(entry() == "room,way=b" && bench.view.describe().at("page") == "comparison-cases","Select a row");
    bench.click(100,206+34+10,2);
    view = bench.shown();
    check(view.at("page") == "comparison" && view.at("case") == "room,way=b" && view.at("frame") == 0,"Open a row");

    // Jumps agree with what the verifier measured.
    const auto& straight = *runs.cases[1].series[0].result()->measured;
    bench.key(SDL_SCANCODE_C);
    check(bench.at() == straight.contacts.front() && std::abs(double(bench.at())/50-*straight.first_contact) < 1e-9,"Contact");
    bench.key(SDL_SCANCODE_D);
    check(bench.at() == 0,"Back to the first different command");
    bench.key(SDL_SCANCODE_RIGHT);
    bench.key(SDL_SCANCODE_RIGHT);
    bench.key(SDL_SCANCODE_LEFT);
    check(bench.at() == 1,"Single steps");
    bench.key(SDL_SCANCODE_LEFT);
    bench.key(SDL_SCANCODE_LEFT);
    check(bench.at() == 0,"Nothing before the start");
    bench.click(344,700);
    bench.pointer(SDL_MOUSEBUTTONDOWN,344,700);
    bench.pointer(SDL_MOUSEMOTION,344+454,300);
    bench.pointer(SDL_MOUSEBUTTONUP,344+454,300);
    bench.pointer(SDL_MOUSEMOTION,344+908,300);
    check(bench.at() == 24,"Drag along the clock");
    bench.click(1000,40); // the next case
    check(bench.view.describe().at("case") == "room,way=c" && bench.at() == 40,"Next case at its first difference");
    bench.key(SDL_SCANCODE_UP);
    bench.key(SDL_SCANCODE_UP);
    check(bench.view.describe().at("case") == "room,way=a" && bench.at() == 0,"Cases without a difference open at the start");

    // Every other policy is one key away, and so are the repeats of one that
    // did not repeat itself.
    bench.key(SDL_SCANCODE_R);
    check(bench.view.describe().at("right").at("policy") == "around","Repeats that agree need no view of their own");
    bench.key(SDL_SCANCODE_TAB);
    bench.key(SDL_SCANCODE_TAB);
    view = bench.shown();
    check(view.at("right").at("policy") == "unsteady" && view.at("right").at("counts") == false &&
          view.at("right").at("outcome") == "not repeatable" && view.at("left").at("counts") == true,"A policy that did not repeat");
    bench.key(SDL_SCANCODE_R);
    view = bench.shown();
    check(view.at("left").at("policy") == "unsteady" && view.at("left").at("drive") == 1 && view.at("right").at("drive") == 2 &&
          view.at("frame") == 28,"Where its repeats part: "+view.dump());
    bench.key(SDL_SCANCODE_R);
    check(bench.view.describe().at("left").at("policy") == "straight","Back to both policies");

    // Nothing but the picture is ever drawn inside its frame. One image stays
    // while contact begins and the numbers around it change.
    bench.key(SDL_SCANCODE_ESCAPE);
    bench.key(SDL_SCANCODE_TAB);
    while (bench.view.describe().at("right").at("policy") != "around" || bench.view.describe().at("left").at("policy") != "straight") bench.key(SDL_SCANCODE_TAB);
    while (entry() != "room,way=b") bench.key(SDL_SCANCODE_DOWN);
    bench.key(SDL_SCANCODE_RETURN);
    const auto screen = [&](std::size_t position) {
        bench.key(SDL_SCANCODE_HOME);
        for (std::size_t i=0;i<position/4;++i) bench.key(SDL_SCANCODE_PAGEDOWN);
        for (std::size_t i=0;i<position%4;++i) bench.key(SDL_SCANCODE_RIGHT);
        check(bench.shown().at("frame") == position,"Position");
        bench.view.draw();
        return feedback_pixels(display);
    };
    const auto contact = straight.contacts.front();
    check(contact%4 > 0,"Contact between two images");
    const auto free = screen(contact-1), touching = screen(contact);
    // Left camera on an 800 x 534 screen: 544 x 408 at (52,98) of the canvas.
    const auto raster = [](const DecodedImage& image) { return crop(image,34,79,338,253); };
    check(raster(free) == raster(touching) && free.rgb != touching.rgb && crop(free,10,400,150,110) != crop(touching,10,400,150,110),
          "Evaluator readouts belong outside the camera");
    // The cursor stands where a click would have put it.
    const auto lit = [&](int x) {
        bench.view.draw();
        const auto image = feedback_pixels(display);
        return image.rgb[3*std::size_t(image.size.width*(17+652*5/8)+x*5/8)] > 200;
    };
    bench.key(SDL_SCANCODE_HOME);
    check(lit(344) && !lit(344+908),"Cursor at the start");
    bench.key(SDL_SCANCODE_END);
    check(!lit(344) && lit(344+908),"Cursor at the end");
    bench.key(SDL_SCANCODE_F1);
    bench.key(SDL_SCANCODE_ESCAPE);
    check(bench.view.describe().at("page") == "comparison" && bench.view.running(),"Escape closes the menu first");

    // Playback follows the clock once the pictures are there.
    bench.key(SDL_SCANCODE_END);
    bench.key(SDL_SCANCODE_SPACE);
    check(bench.at() == 0,"Play again from the start");
    const auto begun = monotonic_us();
    for (int i=0;i<2000 && bench.at()<24;++i) {
        bench.view.update(begun+500000);
        SDL_Delay(1);
    }
    check(bench.at() >= 24 && bench.at() <= 26 && bench.view.describe().at("playing") == true,"Half a second is 25 steps, not "+std::to_string(bench.at()));
    for (int i=0;i<2000 && bench.view.describe().at("playing") == true;++i) {
        bench.view.update(begun+5000000);
        SDL_Delay(1);
    }
    check(bench.at() == 48 && bench.view.describe().at("playing") == false,"Playback stops at the end");
    bench.key(SDL_SCANCODE_ESCAPE);
    bench.key(SDL_SCANCODE_ESCAPE);
    check(!bench.view.running(),"Close from the list");
}

// Whatever is wrong with the evidence, every page stays usable and honest.
void problems(SDL_Renderer* display, const Assets& assets, const Camera& renderer, const fs::path& saves) {
    Comparison made(assets,renderer,1,{"straight","lost","gone"},2);
    for (const char* name : {"a","b","c"}) {
        const auto id = std::string("room,way=")+name;
        made.start(id,"room",{{"way",name}},room());
        made.drive(id,"straight",1,ahead);
        made.drive(id,"lost",1,ahead,name[0] == 'a' ? 5 : name[0] == 'b' ? 0 : Comparison::decisions);
        made.drive(id,"gone",1,around);
    }
    made.record["check"]["selected"][0]["warnings"] = {"forward","dark"};
    // In the last case the second and third policy have nothing to show.
    for (const char* name : {"lost","gone"}) fs::remove(made.directory.path/("tapes/room,way=c/"+std::string(name)+"-1.json"));
    made.write();
    const auto visit = [&](const fs::path& directory, const std::function<void(Bench&,const Json&)>& verify) {
        Bench bench(display,directory,saves,assets);
        bench.shown();
        bench.key(SDL_SCANCODE_O);
        bench.key(SDL_SCANCODE_HOME);
        for (;;) {
            bench.key(SDL_SCANCODE_RETURN);
            const auto view = bench.shown();
            verify(bench,view);
            for (int pair=0;pair<3;++pair) // and back to the first one
                for (const auto code : {SDL_SCANCODE_I,SDL_SCANCODE_D,SDL_SCANCODE_C,SDL_SCANCODE_V,SDL_SCANCODE_END,SDL_SCANCODE_PAGEUP,SDL_SCANCODE_R,
                                        SDL_SCANCODE_SPACE,SDL_SCANCODE_SPACE,SDL_SCANCODE_V,SDL_SCANCODE_I,SDL_SCANCODE_TAB}) {
                    bench.key(code);
                    if (code != SDL_SCANCODE_SPACE) bench.shown(); // start and stop, without waiting for the end
                }
            bench.key(SDL_SCANCODE_ESCAPE);
            bench.key(SDL_SCANCODE_DOWN);
            if (bench.view.describe().at("case") == view.at("case")) return;
        }
    };
    visit(made.directory.path,[](Bench& bench, const Json& view) {
        const auto id = view.at("case").get<std::string>();
        const auto& lost = view.at("right");
        check(view.at("left").at("counts") == true && lost.at("counts") == false,"Exclusion in "+id);
        if (id == "room,way=a") {
            check(lost.at("outcome") == "failed at 0.40 s. ValueError: no idea" && view.at("frame") == 20,"Opens where the policy failed: "+view.dump());
            check(picture(view,"right").at("step") == 20 && picture(view,"right").at("received") == true,"The image that it failed on");
            bench.key(SDL_SCANCODE_END);
            const auto after = bench.shown();
            check(after.at("frame") == 48 && picture(after,"right").at("step") == 20 && picture(after,"left").at("step") == 44,"The other drive goes on");
        } else if (id == "room,way=b") {
            check(view.at("frame") == 0 && picture(view,"right").at("step") == 0,"Failed on the first image");
        } else check(lost.at("drive").is_null() && picture(view,"right").is_null() &&
                     lost.at("outcome") == "invalid evidence. The tape is missing or linked" && picture(view,"left").at("current") == true,
                     "Without a tape there is nothing to show: "+view.dump());
    });

    // A single policy has no visible pairwise filters, even if it counts.
    {
        Comparison single(assets,renderer,1,{"alone"});
        single.start("room","room",{},room());
        single.drive("room","alone",1,ahead);
        single.write();
        Bench bench(display,single.directory.path,saves,assets);
        bench.shown();
        bench.key(SDL_SCANCODE_RIGHT);
        check(bench.shown().at("filter") == "all","Single policy selected an invisible pair filter");
    }

    // A drive can fail before delivery. A preview must disappear when the
    // inspector switches back to received images, even with no next image.
    {
        Comparison early(assets,renderer,1,{"first","second"});
        early.start("room","room",{},room());
        early.drive("room","first",1,ahead);
        early.drive("room","second",1,ahead,0);
        auto& failed = early.record["runs"][1];
        const auto path = early.directory.path/failed.at("tape").get<std::string>();
        Tape empty(Tape::load(path).configuration(),{80,60,.8},true);
        empty.save(path);
        failed["firstImageSha256"] = nullptr;
        early.write();
        Bench bench(display,early.directory.path,saves,assets);
        bench.shown();
        bench.key(SDL_SCANCODE_RETURN);
        const auto received = bench.shown();
        check(!received.at("right").at("drive").is_null() && picture(received,"right").is_null(),"Empty drive");
        bench.key(SDL_SCANCODE_V);
        check(picture(bench.shown(),"right").at("received") == false,"Preview with no delivered image");
        bench.key(SDL_SCANCODE_V);
        check(picture(bench.shown(),"right").is_null(),"A preview stayed on the received page");
    }

    // The same pair without anything to show can also be the first to open.
    {
        Bench bench(display,made.directory.path,saves,assets);
        bench.shown();
        bench.key(SDL_SCANCODE_TAB);
        bench.key(SDL_SCANCODE_TAB);
        while (bench.view.describe().at("case") != "room,way=c") bench.key(SDL_SCANCODE_DOWN);
        bench.key(SDL_SCANCODE_RETURN);
        const auto view = bench.shown();
        check(view.at("left").at("drive").is_null() && view.at("right").at("drive").is_null() && view.at("frame") == 0 &&
              view.at("sameImages").is_null() && view.at("sameCommands").is_null(),"A pair without any drive: "+view.dump());
    }

    // Other recordings keep their own inspector.
    check(holds_policy_runs(made.directory.path),"A comparison is known by its record");
    write_recording_file(made.directory.path/"manifest.json",std::string("{}"));
    check(!holds_policy_runs(made.directory.path) && !holds_policy_runs(saves),"Another kind of recording");
    fs::remove(made.directory.path/"manifest.json");

    // One policy, and its second drive was never made.
    auto record = made.record;
    record["policies"].erase(2);
    record["policies"].erase(1);
    record["schedule"]["repeats"] = 2;
    record["complete"] = false;
    for (std::size_t i : {8,7,5,4,2,1}) record["runs"].erase(i);
    made.write(record);
    visit(made.directory.path,[](Bench&, const Json& view) {
        check(view.at("left").at("outcome") == "missing repeats" && view.at("left").at("counts") == false && view.at("right").at("drive").is_null() &&
              picture(view,"left").at("current") == true,"A partial comparison of one policy: "+view.dump());
    });
}

// An hour has no less to say than a second, but its first replay takes a
// while. Until it gets to the position, no state is claimed.
void long_drive(SDL_Renderer* display, const Assets& assets, const Camera& renderer, const fs::path& saves) {
    Comparison made(assets,renderer,1,{"straight","around"});
    add_cases(made);
    made.write(with_drive(made,circle(assets,Tape::max_steps),1,2));
    Bench bench(display,made.directory.path,saves,assets);
    bench.shown();
    bench.key(SDL_SCANCODE_RETURN);
    bench.key(SDL_SCANCODE_END);
    bench.view.update();
    bench.view.draw();
    const auto report = [&] {
        bench.key(SDL_SCANCODE_F2);
        bench.key(SDL_SCANCODE_S,KMOD_CTRL);
        bench.key(SDL_SCANCODE_F2);
        check(fs::directory_iterator(saves) != fs::directory_iterator(),"No feedback was saved");
        const auto path = fs::directory_iterator(saves)->path();
        auto result = review_feedback(path,assets);
        fs::remove_all(path);
        return result;
    };
    auto early = report();
    check(early.at("state").is_null() && early.at("view").at("frame") == Tape::max_steps && picture(early.at("view"),"left").is_null(),
          "Feedback before the replay got there: "+early.at("view").dump());
    const auto view = bench.shown();
    check(picture(view,"left").at("step") == Tape::max_steps-600 && view.at("sameImages") == true && view.at("sameCommands").is_null(),"The end of an hour");
    early = report();
    check(early.at("state").at("verified") == true && early.at("state").at("left").at("car").at("frame") == Tape::max_steps,"Feedback after an hour");
    const auto begun = monotonic_us();
    bench.key(SDL_SCANCODE_HOME);
    bench.view.update();
    bench.view.draw();
    check(monotonic_us()-begun < 500000,"Drawing grows with the length of a drive");
}

void feedback(SDL_Renderer* display, const Assets& assets, const Camera& renderer, const fs::path& saves) {
    Comparison made(assets,renderer,1,{"straight","around"},2);
    add_cases(made);
    made.write();
    const auto before = tree(made.directory.path);
    Bench bench(display,made.directory.path,saves,assets);
    bench.shown();
    const auto save = [&] {
        bench.key(SDL_SCANCODE_F2);
        bench.pointer(SDL_MOUSEBUTTONDOWN,500,400); // ink, not a click on the page
        bench.pointer(SDL_MOUSEMOTION,560,440);
        bench.pointer(SDL_MOUSEBUTTONUP,560,440);
        bench.key(SDL_SCANCODE_RIGHT);
        bench.key(SDL_SCANCODE_S,KMOD_CTRL);
        bench.key(SDL_SCANCODE_F2);
        check(fs::directory_iterator(saves) != fs::directory_iterator(),"No feedback was saved");
        return fs::directory_iterator(saves)->path();
    };
    auto path = save();
    auto report = review_feedback(path,assets);
    check(report.at("view").at("page") == "comparison-cases" && report.at("state").is_null() && report.at("marks") == 1 && !fs::exists(path/"left.json"),
          "Feedback on the list");
    fs::remove_all(path);

    bench.key(SDL_SCANCODE_RETURN);
    bench.shown();
    for (int i=0;i<3;++i) bench.key(SDL_SCANCODE_RIGHT);
    const auto shown = bench.shown();
    path = save();
    report = review_feedback(path,assets);
    const auto& state = report.at("state");
    const auto& right = state.at("right");
    check(report.at("view") == shown && report.at("marks") == 1 && state.at("verified") == true && state.at("frame") == 3*4+2+3 &&
          state.at("firstDifferentStep") == 3*4+2 && right.at("imageStep") == 16 && right.at("sourceStep") == 12 &&
          right.at("command").at("steering") == .9 && right.at("car").at("frame") == 17 && state.at("left").at("command").at("steering") == 0,
          "Feedback names the case, both drives and the step: "+state.dump());
    check(report.dump().find(made.directory.path.string()) == std::string::npos && bench.at() == 17,"Feedback has a path, or editing moved the page");
    check(read_recording_file<std::string>(path/"right.json",1<<24) ==
          read_recording_file<std::string>(made.directory.path/"tapes/room,light=day/around-1.json",1<<24),"The complete tape goes with the report");

    // Each of these would describe another moment than the one on the screen.
    const auto original = read_json(path/"report.json");
    const auto rejects = [&](const char* what, const std::function<void(Json&)>& change) {
        auto altered = original;
        change(altered);
        auto& inner = altered["state"];
        inner.erase("stateFnv32");
        inner["stateFnv32"] = recording_checksum(inner.dump());
        altered.erase("reportFnv32");
        altered["reportFnv32"] = recording_checksum(altered.dump());
        write_recording_file(path/"report.json",altered.dump());
        try { review_feedback(path,assets); }
        catch (const std::exception&) { return; }
        throw std::runtime_error(std::string("Accepted feedback with ")+what);
    };
    rejects("another image step",[](Json& r) { r["state"]["right"]["imageStep"] = 12; });
    rejects("another source",[](Json& r) { r["state"]["right"]["sourceStep"] = 16; });
    rejects("another command",[](Json& r) { r["state"]["left"]["command"]["steering"] = .1; });
    rejects("another pose",[](Json& r) { r["state"]["right"]["car"]["pose"]["x"] = 0; });
    rejects("another delay",[](Json& r) { r["state"]["schedule"]["delay"] = 1; });
    rejects("another first difference",[](Json& r) { r["state"]["firstDifferentStep"] = 10; });
    rejects("another picture",[](Json& r) { r["view"]["right"]["image"]["step"] = 12; });
    rejects("a preview reported as a delivery",[](Json& r) {
        r["view"]["cameras"] = "step";
        for (const auto* name : {"left","right"}) r["view"][name]["image"]["step"] = 17;
    });
    rejects("a wrong display size",[](Json& r) { r["view"]["right"]["image"]["height"] = 144; });
    rejects("an incorrect delay marker",[](Json& r) { r["view"]["left"]["image"]["current"] = false; });
    rejects("a capture at another step",[](Json& r) { r["capture"]["frame"] = r["view"]["frame"] = 18; });
    rejects("an incorrect policy schedule",[](Json& r) { r["state"]["schedule"]["delay"] = 3; });
    rejects("another position",[](Json& r) { r["view"]["frame"] = 16; });
    rejects("a missing drive",[](Json& r) { r["state"]["right"] = nullptr; });
    // The trajectory in a tape must be the one of its commands.
    auto tape = read_json(path/"right.json");
    tape["evaluator"]["pathLength"] = 9.5;
    const auto untouched = read_recording_file<std::string>(path/"right.json",1<<24);
    write_recording_file(path/"right.json",tape.dump());
    rejects("a tape with another result",[](Json& r) { r["state"]["right"]["evaluator"]["pathLength"] = 9.5; });
    write_recording_file(path/"elsewhere.json",untouched);
    fs::remove(path/"right.json");
    fs::create_symlink(path/"elsewhere.json",path/"right.json");
    rejects("a linked tape",[](Json&) {});
    fs::remove(path/"right.json");
    fs::rename(path/"elsewhere.json",path/"right.json");
    write_recording_file(path/"report.json",original.dump());
    check(review_feedback(path,assets).at("state").at("verified") == true,"The original report still holds");
    fs::copy_file(path/"left.json",path/"right.json",fs::copy_options::overwrite_existing);
    try {
        review_feedback(path,assets);
        throw std::logic_error("Accepted feedback with the tape of another drive");
    } catch (const std::invalid_argument&) {}
    check(tree(made.directory.path) == before,"Feedback changed the comparison");
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 2,"Pass the native resource directory");
        if (SDL_Init(SDL_INIT_EVENTS) < 0) throw std::runtime_error(SDL_GetError());
        {
            const std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)> screen(
                SDL_CreateRGBSurfaceWithFormat(0,800,534,32,SDL_PIXELFORMAT_RGBA32),SDL_FreeSurface);
            check(bool(screen),"Missing screen");
            const std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> display(
                SDL_CreateSoftwareRenderer(screen.get()),SDL_DestroyRenderer);
            check(bool(display),"Missing renderer");
            const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(fs::path(argv[1])/"assets"));
            const Camera renderer = make_renderer("software",1);
            const TempDir saves;
            memory();
            identity(display.get(),assets,renderer,saves.path);
            waiting(display.get(),assets,renderer,saves.path);
            controls(display.get(),assets,renderer,saves.path);
            problems(display.get(),assets,renderer,saves.path);
            long_drive(display.get(),assets,renderer,saves.path);
            feedback(display.get(),assets,renderer,saves.path);
        }
        SDL_Quit();
        std::cout << "Pictures, waits, controls, problems and feedback agree\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
