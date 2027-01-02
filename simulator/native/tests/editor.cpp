// Edit maps with real pointer and key events on a software screen: place, turn
// and resize objects, type values, save, reopen and drive them.
#include "lab/desktop/application.hpp"
#include "lab/desktop/feedback_image.hpp"
#include "lab/files.hpp"
#include "lab/scene.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
namespace fs = std::filesystem;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// The plan shows a room of 6 x 6 U at 640/(1.12*6) pixels per U around (444,396).
constexpr double scale = 640/(1.12*6);

class Desk {
public:
    Desk(SDL_Renderer* display, const fs::path& root, const fs::path& saves)
        : display_(display), app(display,root,saves,make_renderer("software",1)) {}

    void key(SDL_Scancode code, Uint16 mod = 0, bool repeat = false) {
        SDL_Event e{};
        e.type = SDL_KEYDOWN;
        e.key.keysym.scancode = code;
        // Without a window there is no keyboard layout to ask.
        if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_9) e.key.keysym.sym = '1'+(code-SDL_SCANCODE_1);
        e.key.keysym.mod = mod;
        e.key.repeat = repeat;
        app.handle(e);
    }
    void type(const std::string& text) {
        for (char c : text) {
            SDL_Event e{};
            e.type = SDL_TEXTINPUT;
            e.text.text[0] = c;
            app.handle(e);
        }
    }
    // A value as someone types it: open the entry, replace the text, confirm.
    void enter(const std::string& text) { key(SDL_SCANCODE_RETURN); type(text); key(SDL_SCANCODE_RETURN); }
    void pointer(Uint32 type, double x, double y, bool held = false, int clicks = 1) {
        SDL_Event e{};
        e.type = type;
        if (type == SDL_MOUSEMOTION) {
            e.motion.x = int(std::lround(x));
            e.motion.y = int(std::lround(y));
            e.motion.state = held ? SDL_BUTTON_LMASK : 0;
        } else {
            e.button.button = SDL_BUTTON_LEFT;
            e.button.x = int(std::lround(x));
            e.button.y = int(std::lround(y));
            e.button.clicks = Uint8(clicks);
        }
        app.handle(e);
    }
    void click(double x, double y) {
        app.draw();
        pointer(SDL_MOUSEMOTION,x,y);
        pointer(SDL_MOUSEBUTTONDOWN,x,y);
        pointer(SDL_MOUSEBUTTONUP,x,y);
    }
    void drag(SDL_FPoint from, SDL_FPoint to) {
        app.draw();
        pointer(SDL_MOUSEMOTION,from.x,from.y);
        pointer(SDL_MOUSEBUTTONDOWN,from.x,from.y);
        for (int i=1;i<=8;++i) pointer(SDL_MOUSEMOTION,from.x+(to.x-from.x)*i/8,from.y+(to.y-from.y)*i/8,true);
        pointer(SDL_MOUSEBUTTONUP,to.x,to.y);
    }
    static SDL_FPoint at(double x, double z) { return {float(444+x*scale),float(396+z*scale)}; }
    void wheel(int by) {
        SDL_Event e{};
        e.type = SDL_MOUSEWHEEL;
        e.wheel.y = by;
        app.handle(e);
    }

    DecodedImage show() {
        for (int i=0;i<30000 && !app.current_image();++i) {
            app.update(0);
            SDL_Delay(1);
        }
        check(app.current_image(),"The page never settles");
        app.draw();
        return feedback_pixels(display_);
    }

    const SceneEdit& scene() const {
        check(app.editor() && app.editor()->scene(),"No map is open");
        return *app.editor()->scene();
    }
    const Json& document() const { return scene().document(); }
    const Json& object(const std::string& id) const {
        for (const char* list : {"obstacles","instances"})
            for (const auto& entry : document().at("map").at(list)) if (entry.at("id") == id) return entry;
        throw std::runtime_error("No object called "+id);
    }
    Json page() const { return app.editor()->describe(); }
    bool running() const { return app.running(); }

private:
    SDL_Renderer* display_;
public:
    Application app;
};

bool near(const Json& value, double expected) { return std::abs(value.get<double>()-expected) < 1e-6; }

// From the menu to a saved map, and back to it from the list of maps.
void round_trip(SDL_Renderer* display, const fs::path& root, const fs::path& work) {
    Desk desk(display,root,work/"runs");
    for (int i=0;i<4;++i) desk.key(SDL_SCANCODE_DOWN);
    desk.key(SDL_SCANCODE_RETURN);
    check(desk.page().at("choosing") == true && !desk.app.editor()->scene(),"The list of maps");
    desk.show();
    desk.key(SDL_SCANCODE_RETURN); // an empty room
    desk.show();
    check(desk.document().at("scenarioId") == "room" && desk.page().at("fits") == true && desk.page().at("modified") == false,"A new room");

    // Name it, and give it a box in front of the car.
    desk.enter("bay 7");
    desk.key(SDL_SCANCODE_S,KMOD_CTRL);
    check(!fs::exists(work/"runs"/"maps"),"Saved a name that cannot be a file");
    desk.enter("bay-7");
    desk.click(557,40); // Add box
    check(desk.page().at("object") == "box" && desk.page().at("panel") == "object","A new box is not selected");
    desk.drag(desk.at(0,0),desk.at(.51,-.49));
    check(near(desk.object("box").at("x"),.5) && near(desk.object("box").at("z"),-.5),"Drag to the grid: "+desk.object("box").dump());

    desk.drag(desk.at(.7,-.4),desk.at(1,-.4));
    check(near(desk.object("box").at("x"),.8),"The box jumps to the pointer: "+desk.object("box").dump());
    desk.drag(desk.at(.6,-.4),desk.at(.3,-.4));

    // Grab the corner at the lower right, then the dot above the box.
    desk.drag(desk.at(.8,-.3),desk.at(1.1,.1));
    auto box = desk.object("box");
    check(near(box.at("width"),.9) && near(box.at("depth"),.8) && near(box.at("x"),.65) && near(box.at("z"),-.3),"Resize from a corner: "+box.dump());
    const auto handle = desk.at(.65,-.7);
    desk.drag({handle.x,handle.y-28},desk.at(-.35,-.28));
    check(near(desk.object("box").at("rotationRadians"),pi/2),"Turn with the dot: "+desk.object("box").dump());

    // An object can remain selected when returning to its tab. Controls on
    // the car and camera tabs must never act on that hidden selection.
    desk.click(1115,405); // Car
    const auto before_turn = desk.document();
    const auto nose = desk.at(0,2.1-.235);
    desk.drag({nose.x,nose.y-28},desk.at(.8,2.1));
    check(near(desk.document().at("spawn").at("headingRadians"),0) &&
          desk.document().at("map") == before_turn.at("map"),"The car handle turned a hidden object");
    desk.key(SDL_SCANCODE_Z,KMOD_CTRL);
    check(desk.document() == before_turn,"Undo the car turn");
    desk.key(SDL_SCANCODE_D,KMOD_CTRL);
    check(desk.document() == before_turn,"The car tab duplicated a hidden object");
    desk.key(SDL_SCANCODE_TAB);
    desk.key(SDL_SCANCODE_DELETE);
    check(desk.document() == before_turn,"The camera tab deleted a hidden object");

    // An object of the catalog, by name.
    desk.key(SDL_SCANCODE_A);
    desk.type("sla");
    desk.show();
    desk.key(SDL_SCANCODE_RETURN);
    check(desk.page().at("object") == "slalom" && desk.page().at("choosing") == false,"Add an object by name");
    desk.key(SDL_SCANCODE_LEFTBRACKET);
    desk.key(SDL_SCANCODE_RIGHTBRACKET);
    desk.key(SDL_SCANCODE_RIGHTBRACKET,0,true);
    check(near(desk.object("slalom").at("rotationRadians"),-pi/12),"Turn with a key");
    desk.key(SDL_SCANCODE_Z,KMOD_CTRL);
    check(near(desk.object("slalom").at("rotationRadians"),pi/12),"Undo a held turn");
    const auto count = desk.scene().objects().size();
    desk.click(972,714); // Duplicate
    check(desk.scene().objects().size() == count+1 && desk.page().at("object") == "slalom-2","Duplicate");
    desk.key(SDL_SCANCODE_DELETE);
    check(desk.scene().objects().size() == count && desk.page().at("panel") == "room","Delete");

    // The car: shorter, somewhere else, with another camera.
    desk.click(444,396+2.1*scale);
    check(desk.page().at("panel") == "car","Select the car");
    desk.drag(desk.at(0,2.1),desk.at(-1.02,1.49));
    check(near(desk.document().at("spawn").at("x"),-1) && near(desk.document().at("spawn").at("z"),1.5),"Drag the car");
    for (int i=0;i<3;++i) desk.key(SDL_SCANCODE_DOWN);
    desk.enter("0.4");
    check(std::abs(desk.scene().configuration().vehicle.radius-.4*.26/.47) < 1e-12,"Type a length");
    desk.key(SDL_SCANCODE_RIGHT); desk.key(SDL_SCANCODE_LEFT);
    desk.key(SDL_SCANCODE_DOWN); desk.key(SDL_SCANCODE_DOWN);
    const auto untouched = desk.document();
    desk.key(SDL_SCANCODE_RETURN); desk.key(SDL_SCANCODE_RETURN); // 37.24225668 degrees, and a few more digits
    check(desk.document() == untouched && desk.page().at("typing") == false,"Looking at a value changed it");
    desk.key(SDL_SCANCODE_UP); desk.key(SDL_SCANCODE_UP);
    desk.key(SDL_SCANCODE_TAB);
    desk.key(SDL_SCANCODE_2); // a digit starts to type at once
    check(desk.page().at("typing") == true && desk.page().at("value") == "0.16 U","Typing changed the value early: "+desk.page().dump());
    desk.type("5");
    desk.key(SDL_SCANCODE_RETURN);
    check(desk.page().at("typing") == true && desk.page().at("value") == "0.16 U","A height of 25 U was accepted");
    desk.show();
    for (int i=0;i<2;++i) desk.key(SDL_SCANCODE_BACKSPACE);
    desk.type("0.21");
    desk.key(SDL_SCANCODE_RETURN);
    check(desk.document().at("camera").at("height") == .21 && desk.page().at("typing") == false,"Correct a refused height");

    desk.key(SDL_SCANCODE_S,KMOD_CTRL);
    const auto file = work/"runs"/"maps"/"bay-7.json";
    check(fs::exists(file) && read_scene(file) == desk.document() && desk.page().at("modified") == false,"Save");
    const auto saved = desk.document();
    const auto seen = desk.show();
    desk.key(SDL_SCANCODE_ESCAPE);
    check(!desk.app.editor() && desk.running(),"Leave the editor");

    // It is in the list now. Open it with the pointer, and nothing has changed.
    desk.key(SDL_SCANCODE_RETURN);
    desk.show();
    desk.click(285,160);
    check(desk.document() == saved && desk.page().at("modified") == false,"Reopen from the list");
    const auto again = desk.show();
    check(again.size.width == seen.size.width,"Screen size");
    desk.key(SDL_SCANCODE_ESCAPE);

    // Drive it, and come back to it.
    desk.app.edit(file);
    desk.key(SDL_SCANCODE_R);
    check(desk.app.drive() && desk.app.drive()->mode() == Mode::drive && !desk.app.drive()->paused() &&
          desk.app.world().configuration.document == saved,"A drive of another scene");
    desk.key(SDL_SCANCODE_P);
    SDL_Event hold{};
    hold.type = SDL_KEYDOWN;
    hold.key.keysym.scancode = SDL_SCANCODE_W;
    desk.app.handle(hold);
    for (int i=0;i<30;++i) desk.key(SDL_SCANCODE_PERIOD);
    check(desk.app.world().frame == 30 && desk.app.world().pose.position.z < 1,"The car does not drive");
    check(desk.app.save(),"Save the drive");
    desk.key(SDL_SCANCODE_L); // nothing from the options goes into the replay
    check(desk.app.drive()->mode() == Mode::replay && !desk.app.drive()->comparison(),"A replay compares with the options");
    desk.key(SDL_SCANCODE_ESCAPE);
    check(!desk.app.drive() && desk.app.editor() && desk.document() == saved,"Back to the editor");
    desk.key(SDL_SCANCODE_TAB);
    check(desk.page().at("panel") == "object","The menu covers the editor");
    for (const auto& entry : fs::directory_iterator(work/"runs"))
        if (entry.path().extension() == ".json") {
            const auto report = replay(Tape::load(entry.path()),desk.app.assets());
            check(report.at("verified") == true && report.at("scenarioId") == "bay-7","The drive does not replay: "+report.dump());
        }
}

// What the preview says does not depend on the options of a drive, but a drive
// takes over the rendering that the preview had.
void options(SDL_Renderer* display, const fs::path& root, const fs::path& work) {
    Desk desk(display,root,work/"options");
    desk.key(SDL_SCANCODE_DOWN); desk.key(SDL_SCANCODE_DOWN);
    desk.key(SDL_SCANCODE_RETURN);
    desk.key(SDL_SCANCODE_TAB);
    for (int i=0;i<5;++i) desk.key(SDL_SCANCODE_DOWN);
    desk.key(SDL_SCANCODE_RIGHT); // a Pi 4
    desk.key(SDL_SCANCODE_ESCAPE);
    desk.app.set_rendering(Rendering::picar_v1);
    desk.app.edit(work/"older.json");
    desk.key(SDL_SCANCODE_G);
    check(desk.app.editor()->rendering() == Rendering::standard,"Leave the original PiCar rendering");
    desk.key(SDL_SCANCODE_G);
    check(desk.app.editor()->rendering() == Rendering::picar_v1,"Lost the original PiCar rendering");
    desk.key(SDL_SCANCODE_ESCAPE);
    desk.app.set_rendering(Rendering::standard);
    desk.app.edit(work/"options-map.json");
    desk.show();
    check(desk.page().at("warnings").empty() && desk.page().at("camera") == true,"The check of a new room: "+desk.page().dump());
    desk.key(SDL_SCANCODE_G);
    desk.show();
    desk.key(SDL_SCANCODE_R);
    desk.key(SDL_SCANCODE_1);
    desk.show();
    check(desk.app.editor()->rendering() == Rendering::picar,"Preview in another rendering");
    desk.key(SDL_SCANCODE_F2);
    desk.key(SDL_SCANCODE_S,KMOD_CTRL);
    desk.key(SDL_SCANCODE_ESCAPE);
    for (const auto& entry : fs::directory_iterator(work/"options"))
        check(review_feedback(entry.path(),desk.app.assets()).at("view").at("rendering") == "picar","The drive has another camera than the preview");
    desk.key(SDL_SCANCODE_ESCAPE);

    // Turn the car towards the wall behind it. The warning names it.
    desk.app.edit(root/"maps"/"chaser-depth-obstacles.json");
    desk.click(1113,405);
    desk.key(SDL_SCANCODE_DOWN);
    desk.enter("3.5");
    desk.key(SDL_SCANCODE_DOWN);
    desk.enter("90");
    desk.show();
    const auto warnings = desk.page().at("warnings");
    desk.key(SDL_SCANCODE_RIGHT);
    check(desk.page().at("warnings").is_null() && desk.page().at("camera") == false,"Warnings about an earlier start");
    desk.key(SDL_SCANCODE_LEFT);
    check(!warnings.empty() && warnings[0].get<std::string>().find("blocked by room-wall-south") != std::string::npos,"Warnings: "+warnings.dump());
    desk.key(SDL_SCANCODE_ESCAPE);
    desk.key(SDL_SCANCODE_F1);
    desk.key(SDL_SCANCODE_ESCAPE); // still the answer to the question
    desk.key(SDL_SCANCODE_ESCAPE);
    desk.key(SDL_SCANCODE_D);
    check(!desk.app.editor(),"A list of controls behind the question");
}

// Undo, the view, lists of names, and a start that is blocked.
void plan(SDL_Renderer* display, const fs::path& root, const fs::path& work) {
    Desk desk(display,root,work/"plan");
    desk.app.edit(work/"plan-map.json");
    const auto before = desk.document();
    desk.key(SDL_SCANCODE_B);
    desk.drag(desk.at(0,0),desk.at(0,2));
    check(desk.page().at("fits") == false && !desk.app.editor()->start(),"The car fits in a box");
    const auto blocked = desk.show();
    desk.key(SDL_SCANCODE_R);
    check(!desk.app.drive(),"A blocked car drives");
    desk.key(SDL_SCANCODE_Z,KMOD_CTRL);
    check(desk.page().at("fits") == true && near(desk.object("box").at("z"),0),"A drag is not one change");
    desk.key(SDL_SCANCODE_Z,KMOD_CTRL);
    check(desk.document() == before && desk.page().at("undo") == false,"Undo everything");
    desk.key(SDL_SCANCODE_Y,KMOD_CTRL);
    desk.key(SDL_SCANCODE_Z,Uint16(KMOD_CTRL|KMOD_SHIFT));
    check(desk.page().at("fits") == false,"Redo with both keys");
    desk.key(SDL_SCANCODE_Z,KMOD_CTRL);
    const auto open = desk.show();
    check(blocked.rgb != open.rgb,"A blocked start looks the same");

    // A short click moves nothing, and neither does a look around.
    const auto placed = desk.document();
    desk.pointer(SDL_MOUSEBUTTONDOWN,444,396);
    desk.pointer(SDL_MOUSEMOTION,447,397,true);
    desk.pointer(SDL_MOUSEBUTTONUP,447,397);
    desk.drag(desk.at(-2,-1),desk.at(-1,-1));
    desk.pointer(SDL_MOUSEMOTION,300,300);
    desk.wheel(1);
    desk.wheel(1);
    check(desk.document() == placed,"Looking around changed the map");
    desk.key(SDL_SCANCODE_F);

    // A held key is one change. Values follow the limits of the loader.
    desk.click(1208,405); // Camera
    const auto pitch = desk.document();
    desk.key(SDL_SCANCODE_DOWN);
    for (int i=0;i<6;++i) desk.key(SDL_SCANCODE_RIGHT,0,i > 0);
    check(desk.page().at("value") == "8 deg","Hold a key: "+desk.page().dump());
    desk.key(SDL_SCANCODE_Z,KMOD_CTRL);
    check(desk.document() == pitch,"Undo a held key");

    // Floors and objects come from lists with pictures.
    desk.click(926,405); // Room
    for (int i=0;i<3;++i) desk.key(SDL_SCANCODE_DOWN);
    desk.key(SDL_SCANCODE_RETURN);
    desk.type("oak");
    desk.show();
    desk.key(SDL_SCANCODE_RIGHT);
    desk.key(SDL_SCANCODE_RETURN);
    check(desk.page().at("value") == "oiled-oak" && desk.document().at("map").at("floorMaterial") == "oiled-oak","Choose a floor: "+desk.page().dump());
    desk.key(SDL_SCANCODE_A);
    desk.type("room-wall-h");
    desk.key(SDL_SCANCODE_RETURN);
    check(desk.object("room-wall-horizontal").at("asset") == "room-wall-horizontal","An object with a long name");
    desk.key(SDL_SCANCODE_Z,KMOD_CTRL);
    desk.key(SDL_SCANCODE_A);
    desk.type("no such thing");
    desk.key(SDL_SCANCODE_RETURN);
    desk.show();
    check(desk.page().at("choosing") == true,"Chose from an empty list");
    desk.key(SDL_SCANCODE_ESCAPE);
    check(desk.page().at("choosing") == false && desk.app.editor(),"Close a list");

    // Every label and value has room, in all panels and with a larger car model.
    desk.click(1113,405); // Car
    for (int i=0;i<6;++i) desk.key(SDL_SCANCODE_DOWN);
    desk.key(SDL_SCANCODE_RIGHT);
    Canvas canvas(display);
    desk.key(SDL_SCANCODE_N);
    for (const auto panel : {SceneEdit::Panel::room,SceneEdit::Panel::object,SceneEdit::Panel::car,SceneEdit::Panel::camera})
        for (const auto& setting : desk.scene().settings(panel,std::size_t(4))) {
            check(canvas.measure(setting.label,13) <= 134,"No room for "+setting.label);
            const bool color = setting.field->type == FieldType::color;
            check(canvas.measure(desk.scene().text(setting),color ? 12 : 13) <= (color ? 131 : 153),"No room for "+desk.scene().text(setting));
        }
    check(canvas.measure("255, 255, 255",12) <= 131,"No room for white");
    for (const auto& object : catalog_objects(*desk.app.assets())) check(canvas.measure(object.name,10) <= 168,"No room for "+object.name);
    for (const char* size : {"11.92 x 2.19 x 6.12","0.91 x 0.03, not solid"}) check(canvas.measure(size,10) <= 168,std::string("No room for ")+size);
}

// Changes are neither lost nor written over someone else's.
void keeping(SDL_Renderer* display, const fs::path& root, const fs::path& work) {
    Desk desk(display,root,work/"keeping");
    const auto quit = [&] { SDL_Event e{}; e.type = SDL_QUIT; desk.app.handle(e); };
    const auto original = read_recording_file<std::string>(root/"maps"/"studio.json",1<<20);
    desk.app.edit(root/"maps"/"studio.json");
    check(desk.document().at("scenarioId") == "studio-copy","A bundled map opens under its own name");
    desk.key(SDL_SCANCODE_N);
    desk.key(SDL_SCANCODE_DOWN); desk.key(SDL_SCANCODE_DOWN);
    desk.key(SDL_SCANCODE_RIGHT);
    check(desk.page().at("modified") == true,"An edited copy");
    desk.key(SDL_SCANCODE_ESCAPE);
    check(desk.app.editor(),"Left without a question");
    desk.key(SDL_SCANCODE_ESCAPE); // keep editing
    desk.key(SDL_SCANCODE_ESCAPE);
    desk.click(545,402); // Save
    check(!desk.app.editor() && fs::exists(work/"keeping"/"maps"/"studio-copy.json") &&
          read_recording_file<std::string>(root/"maps"/"studio.json",1<<20) == original,"Save and leave");

    // The second request to quit goes through even with changes.
    desk.app.edit(work/"keeping"/"maps"/"studio-copy.json");
    desk.key(SDL_SCANCODE_B);
    desk.key(SDL_SCANCODE_R);
    check(desk.app.drive(),"Drive");
    quit();
    check(desk.running() && !desk.app.drive() && desk.app.editor(),"Quit from a drive drops the changes");
    desk.show();
    quit();
    check(!desk.running(),"The second request to quit");

    Desk second(display,root,work/"keeping");
    const auto path = work/"keeping"/"maps"/"studio-copy.json";
    second.app.edit(path);
    const auto theirs = scene_text(varied_scene(read_scene(path),{{"fps",50}}));
    write_recording_file(path,theirs);
    second.key(SDL_SCANCODE_B);
    second.key(SDL_SCANCODE_ESCAPE);
    second.key(SDL_SCANCODE_RETURN); // save
    check(second.app.editor() && second.page().at("modified") == true && read_recording_file<std::string>(path,1<<20) == theirs,
          "Wrote over a file that someone else changed");
    second.key(SDL_SCANCODE_ESCAPE);
    second.key(SDL_SCANCODE_D); // discard
    check(!second.app.editor() && read_recording_file<std::string>(path,1<<20) == theirs,"Discard");

    // A map that does not load leaves the menu as it is.
    write_recording_file(work/"broken.json",std::string(R"({"scenarioId":"x","map":{}})"));
    SDL_Event drop{};
    drop.type = SDL_DROPFILE;
    for (const auto& file : {work/"broken.json",path}) {
        drop.drop.file = SDL_strdup(file.string().c_str());
        second.app.handle(drop);
        check(bool(second.app.editor()) == (file == path),"Dropped "+file.filename().string());
    }
}

// A valid hand-written scenario can have a much larger name and turning
// circle than the editor normally creates. Neither changes when displayed.
void imported(SDL_Renderer* display, const fs::path& root, const fs::path& work) {
    Desk desk(display,root,work/"import");
    const auto path = work/"from-code.json";
    auto scene = empty_room(std::string(8192,'x'));
    scene["vehicle"]["maxSteeringAngleRadians"] = 1e-60;
    write_recording_file(path,scene_text(scene));
    desk.app.edit(path);
    desk.key(SDL_SCANCODE_RETURN);
    desk.show();
    desk.key(SDL_SCANCODE_ESCAPE);
    desk.click(1113,405);
    desk.show();
    check(desk.page().at("panel") == "car" && desk.document() == scene,"Displaying a large name or turn changed the map");
}

// A report shows the page and holds the scenario, even if the car cannot start.
void reports(SDL_Renderer* display, const fs::path& root, const fs::path& work) {
    Desk desk(display,root,work/"reports");
    desk.app.edit(work/"report-map.json");
    const auto report = [&] {
        desk.show();
        desk.key(SDL_SCANCODE_F1);
        desk.click(960,70+6+15*38+19); // Feedback, in the list of controls
        check(desk.app.feedback_active(),"Feedback from the controls");
        desk.click(500,500);
        desk.key(SDL_SCANCODE_S,KMOD_CTRL);
        desk.key(SDL_SCANCODE_ESCAPE);
        check(!desk.app.feedback_active() && desk.app.editor(),"Back from feedback");
    };
    desk.key(SDL_SCANCODE_B);
    report();
    desk.drag(desk.at(0,0),desk.at(0,2));
    report();
    int fits = 0, blocked = 0;
    for (const auto& entry : fs::directory_iterator(work/"reports")) {
        const auto found = review_feedback(entry.path(),desk.app.assets());
        const auto& view = found.at("view");
        check(view.at("page") == "edit" && found.at("marks") == 1,"Report of the editor");
        if (view.at("fits") == true) {
            ++fits;
            check(found.at("state").at("verified") == true && found.at("state").at("mode") == "preview","A verified start");
        } else {
            ++blocked;
            check(found.at("state").is_null() && view.at("scene") == desk.document(),"The scene of a blocked start");
        }
    }
    check(fits == 1 && blocked == 1,"Number of reports");
}
}

int main(int argc, char** argv) {
    const auto work = fs::temp_directory_path()/("native-editor-"+new_epoch());
    try {
        if (argc != 2) throw std::invalid_argument("Expected the simulator directory");
        fs::create_directory(work);
        if (SDL_Init(SDL_INIT_EVENTS|SDL_INIT_TIMER) < 0) throw std::runtime_error(SDL_GetError());
        SDL_EventState(SDL_TEXTINPUT,SDL_ENABLE);
        std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)> surface(
            SDL_CreateRGBSurfaceWithFormat(0,Canvas::width,Canvas::height,32,SDL_PIXELFORMAT_RGBA32),SDL_FreeSurface);
        if (!surface) throw std::runtime_error(SDL_GetError());
        std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> display(SDL_CreateSoftwareRenderer(surface.get()),SDL_DestroyRenderer);
        if (!display) throw std::runtime_error(SDL_GetError());
        round_trip(display.get(),argv[1],work);
        options(display.get(),argv[1],work);
        plan(display.get(),argv[1],work);
        keeping(display.get(),argv[1],work);
        imported(display.get(),argv[1],work);
        reports(display.get(),argv[1],work);
        fs::remove_all(work);
        std::cout << "Maps edited, saved, reopened and driven on the desktop\n";
    } catch (const std::exception& error) {
        fs::remove_all(work);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
