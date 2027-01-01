#include "core/lens.hpp"
#include "lab/files.hpp"
#include "lab/images.hpp"
#include "lab/trial.hpp"
#include "lab/views.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::lab;
using Pixels = std::vector<unsigned char>;
constexpr ImageRequest standard{160,120,.8};
constexpr ImageRequest original{160,120,.8,Device::native,Rendering::picar_v1};
constexpr ImageRequest picar{160,120,.8,Device::native,Rendering::picar};

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class F>
void rejects(F&& work, const char* message) {
    try { work(); }
    catch (const std::invalid_argument&) { return; }
    throw std::runtime_error(message);
}

struct Level { double mean, deviation; };
Level level(const Pixels& rgb, ImageSize size, int x0, int y0, int x1, int y1) {
    double sum = 0, squares = 0;
    for (int y=y0;y<y1;++y) for (int x=x0;x<x1;++x) {
        const auto* p = rgb.data()+3*(size_t(y)*size.width+x);
        const double v = .299*p[0]+.587*p[1]+.114*p[2];
        sum += v;
        squares += v*v;
    }
    const double n = double(x1-x0)*(y1-y0), mean = sum/n;
    return {mean,std::sqrt(std::max(0.,squares/n-mean*mean))};
}

// The image model on its own. Light levels are fractions of reference white.
void exposure() {
    const ImageSize size{320,240};
    auto card = [&](double light, double patch = -1) {
        LinearRgbImage image{size,std::vector<double>(size_t(size.width)*size.height*3,light)};
        if (patch >= 0) for (int y=0;y<60;++y) for (int x=0;x<80;++x)
            for (int c=0;c<3;++c) image.channels[3*(size_t(y)*size.width+x)+c] = patch;
        return image;
    };
    auto middle = [&](const Pixels& rgb) { return level(rgb,size,130,100,190,140); };
    const auto grey = middle(develop_picar(card(.4),{300,0,1})), dark = middle(develop_picar(card(.1),{300,0,1}));
    check(std::abs(grey.mean-dark.mean) < 3,"Automatic exposure follows a well lit card");
    const auto dim = middle(develop_picar(card(.4),{20,0,1}));
    check(dim.mean < grey.mean-30 && dim.mean > 40,"A dim room stays underexposed");
    const auto window = develop_picar(card(.4,40),{300,0,1});
    check(level(window,size,10,10,60,50).mean > 250 && middle(window).mean > grey.mean-25,
          "A window clips without darkening the room");
    const auto black = develop_picar(card(.4,0),{300,0,1});
    check(level(black,size,10,10,60,50).mean < 30,"Dark objects keep their contrast");
    rejects([&] { develop_picar(card(.4),{0,0,1}); },"Zero lux accepted");
    rejects([&] { develop_picar({{2,2},{1,2,3}},{}); },"Truncated light accepted");
    for (auto tiny : {ImageSize{1,1},ImageSize{9,3}})
        check(develop_picar({tiny,std::vector<double>(size_t(tiny.width)*tiny.height*3,.2)},{}).size() ==
              size_t(tiny.width)*tiny.height*3,"Small image");
}

// Both renderings must place the world on the same pixels.
void calibration(Json config, const std::shared_ptr<const AssetCatalog>& assets, const Renderer& renderer) {
    const ImageSize size{320,240};
    const double barrel = .3, tangent = std::tan(70*pi/360);
    const LensRays map(size,70,barrel,0), wide(size,70,0,119);
    for (double x : {0.,37.5,160.,319.5}) for (double y : {.5,120.,239.5}) {
        const double nx = 2*x/size.width-1, ny = 1-2*y/size.height, stretch = 1+barrel*(nx*nx+ny*ny);
        const auto ray = map.at(x,y);
        check(std::abs(ray.x-nx*stretch*tangent*4/3) < 1e-12 && std::abs(ray.y-ny*stretch*tangent) < 1e-12 &&
              ray.z == 1,"Map lens changed");
    }
    for (double share : {.25,.5,1.}) {
        const auto ray = wide.at(160+160*share,120);
        check(std::abs(std::atan2(ray.x,ray.z)-share*119*pi/360) < 1e-12 && std::abs(ray.y) < 1e-12,
              "Equidistant lens");
    }

    config["camera"]["barrelDistortion"] = .3;
    for (double fov : {0.,119.}) {
        config["camera"]["fisheyeFovDegrees"] = fov;
        World world(config,assets);
        check(world.configuration.projection.barrel_distortion == (fov ? 0 : .3),"Lens terms stacked");
        auto green = [&](Rendering rendering) {
            auto rgb = render_rgb(world,renderer,ImageRequest{size.width,size.height,.8,Device::native,rendering});
            std::vector<double> value(size_t(size.width)*size.height);
            for (size_t i=0;i<value.size();++i) value[i] = rgb[3*i+1];
            return value;
        };
        const auto a = green(Rendering::standard), b = green(Rendering::picar);
        auto match = [&](int dx, int dy) {
            // Correlate edges, which tone and exposure move little.
            double ab = 0, aa = 0, bb = 0;
            for (int y=8;y<150;++y) for (int x=8;x<size.width-8;++x) {
                const size_t i = size_t(y)*size.width+x, j = i+dy*size.width+dx;
                const double u = std::abs(a[i+1]-a[i-1])+std::abs(a[i+size.width]-a[i-size.width]);
                const double v = std::abs(b[j+1]-b[j-1])+std::abs(b[j+size.width]-b[j-size.width]);
                ab += u*v;
                aa += u*u;
                bb += v*v;
            }
            return ab/std::sqrt(aa*bb);
        };
        const double aligned = match(0,0);
        for (int d : {-2,-1,1,2})
            check(aligned > match(d,0) && aligned > match(0,d),"Rendering moved the scene");
    }
    // A tall custom sensor can extend outside the fisheye. No wrapped
    // second copy of the scene may appear above or below the image circle.
    const LensRays portrait({80,480},70,0,119);
    check(portrait.at(40,1).z == 0 && portrait.at(40,240).z == 1 &&
          fisheye_vertical_fov(119,{80,480}) == 180 && fisheye_vertical_fov(119,size) == 89.25,
          "Fisheye image circle or field of view");
    World tall(config,assets);
    for (auto rendering : {Rendering::standard,Rendering::picar,Rendering::picar_v1}) {
        auto rgb = render_rgb(tall,renderer,ImageRequest{80,480,.8,Device::native,rendering});
        check(level(rgb,{80,480},0,0,80,24).mean < 2,"Wrapped fisheye");
    }
    config["camera"]["fisheyeFovDegrees"] = 30;
    rejects([&] { World(config,assets); },"Invalid lens accepted");
}

void capture_identity(const Json& config, const std::shared_ptr<const AssetCatalog>& assets, const Renderer& renderer) {
    World world(config,assets);
    const auto state = world.native_state();
    const auto before = render_rgb(world,renderer,standard), look = render_rgb(world,renderer,picar);
    check(before == render_rgb(world,renderer,160,120) && look != before,"Default or selected rendering");
    check(render_rgb(world,renderer,standard) == before && world.native_state() == state,"Toggle back");
    check(look == render_rgb(world,*make_renderer("software",4),picar),"Worker count changed an exposure");
    const auto v1 = render_rgb(world,renderer,original);
    check(v1 != look && v1 != before && v1 == render_rgb(world,*make_renderer("software",4),original) &&
          image_request({{"rendering","picar-v1"}}).rendering == Rendering::picar_v1,
          "Original surfaces, selection or repeatability");
    check(capture(world,renderer,original).at("sensor") ==
          stream_frame(world,renderer,original,"camera",0).at("sensor"),"PiCar v1 stream mismatch");
    const auto shot = capture(world,renderer,picar);
    const auto frame = stream_frame(world,renderer,picar,"camera",0);
    const auto& sensor = shot.at("sensor");
    const auto& image = sensor.at("image");
    check(sensor.size() == 1 && image.size() == 5 && image.contains("dataUrl") && image.contains("contentType") &&
          image.contains("width") && image.contains("height") && image.contains("rendererId"),"Sensor contract");
    check(sensor == frame.at("sensor") && shot.at("frameIdentity") == frame.at("frameIdentity") &&
          sensor != capture(world,renderer,standard).at("sensor") && world.native_state() == state,
          "Passive stream differed from capture or ignored rendering");
    check(camera_budget(picar,30).report().at("rendering") == "picar","Profile provenance");
    check(!camera_budget(standard,30).report().contains("rendering") &&
          camera_budget(picar,30).latency_us() == camera_budget(standard,30).latency_us(),"Device timing");
    check(image_request({{"rendering","standard"}},picar).rendering == Rendering::standard &&
          image_request(Json::object(),picar).rendering == Rendering::picar,"Request precedence");
    rejects([] { image_request({{"rendering","photo"}}); },"Unknown rendering accepted");

    // At rest the scene is the same and only the noise of each step differs.
    World again(config,assets);
    for (int i=0;i<3;++i) { world.step(); again.step(); }
    const auto later = render_rgb(world,renderer,picar);
    check(later == render_rgb(again,renderer,picar),"Same step, different exposure");
    double error = 0;
    for (size_t i=0;i<later.size();++i) error += std::abs(int(later[i])-int(look[i]));
    error /= double(later.size());
    check(error > .2 && error < 8,"Temporal noise");

    auto seeded = config;
    seeded["materials"]["seed"] = config.at("materials").at("seed").get<uint32_t>() ^ 1u;
    World changed(seeded,assets);
    for (int i=0;i<3;++i) changed.step();
    const auto field = changed.exposure();
    // Use identical scene light to distinguish noise from changes in the floor texture.
    const LinearRgbImage flat{{160,120},std::vector<double>(3*160*120,.4)};
    check(develop_picar(flat,field) != develop_picar(flat,again.exposure()),
          "Material seed must change the noise");
    auto dim = config;
    dim["map"]["light"]["lux"] = 20;
    World night(dim,assets);
    check(render_rgb(night,renderer,standard) == before,"Light level changed the standard camera");
    const ImageSize size{160,120};
    check(level(render_rgb(night,renderer,picar),size,0,0,160,120).mean+20 < level(look,size,0,0,160,120).mean,
          "Light level missing");
    dim["map"]["light"]["lux"] = 0;
    rejects([&] { World(dim,assets); },"Invalid lux accepted");
}

// Display, recording, rerendering and a fork from a saved decision.
void recordings(const Json& config, const std::shared_ptr<const AssetCatalog>& assets, const Renderer& renderer) {
    World world(config,assets);
    Tape tape(config);
    std::vector<Pixels> jpegs;
    for (int i=0;i<12;++i) {
        jpegs.push_back(render_jpeg(world,renderer,picar));
        world.input = {true,false,.2,1};
        world.step();
        tape.append(world);
    }
    namespace fs = std::filesystem;
    RecordingOutput work(fs::temp_directory_path()/new_epoch());
    EpisodeOptions options;
    options.stride = 4;
    options.image = picar;
    const auto manifest = export_episode(tape,work.directory()/"picar",assets,renderer,options);
    check(manifest.at("rendering") == "picar" && manifest.at("surfaceVersion") == 2 && manifest.at("verified") == true,"Episode rendering");
    check(read_recording_file<Pixels>(work.directory()/"picar"/"images"/"000008.jpg",1<<20) == jpegs[8],
          "Recorded JPEG differs from the capture");
    const auto fork = fork_episode(work.directory()/"picar",work.directory()/"fork",8,2,assets,renderer);
    check(fork.at("verified") == true && read_json(work.directory()/"fork"/"a"/"manifest.json").at("rendering") == "picar",
          "Fork changed the camera");
    // Earlier releases wrote "picar" without a surface version. Recreate
    // that canonical file, including its checksum, with the original pixels.
    options.image = original;
    const auto old_path = work.directory()/"original";
    auto old = export_episode(tape,old_path,assets,renderer,options);
    check(old.at("rendering") == "picar-v1" && !old.contains("surfaceVersion"),"Original renderer identifier");
    old["rendering"] = "picar";
    old.erase("settingsHash");
    old["settingsHash"] = recording_checksum(old.dump());
    write_recording_file(old_path/"manifest.json",old.dump(2)+"\n");
    const auto branches = work.directory()/"original-fork";
    check(fork_episode(old_path,branches,8,2,assets,renderer).at("verified") == true &&
          read_json(branches/"a"/"manifest.json").at("rendering") == "picar-v1",
          "An older episode changed surfaces");
    // A version mismatch must not silently select another renderer.
    old["surfaceVersion"] = 2;
    old.erase("settingsHash");
    old["settingsHash"] = recording_checksum(old.dump());
    write_recording_file(old_path/"manifest.json",old.dump(2)+"\n");
    rejects([&] { fork_episode(old_path,work.directory()/"invalid",8,2,assets,renderer); },
            "Accepted a cut with the wrong surface version");
    options.image = standard;
    check(!export_episode(tape,work.directory()/"standard",assets,renderer,options).contains("rendering"),
          "Default manifest changed");

    Views views(make_renderer("software",1));
    auto show = [&](View view, Rendering rendering, bool taped = false) {
        views.discard();
        views.request(world,view,160,120,0,rendering,.8,taped);
        for (int i=0;i<5000;++i) {
            if (auto frame = views.take()) return frame->rgb;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        throw std::runtime_error("Missing display frame");
    };
    check(show(View::front,Rendering::picar) == decode_jpeg(render_jpeg(world,renderer,picar),{160,120}),
          "Display differs from the delivered JPEG");
    check(show(View::front,Rendering::picar_v1) == decode_jpeg(render_jpeg(world,renderer,original),{160,120}),
          "Original display differs from the delivered JPEG");
    check(show(View::front,Rendering::standard) == render_rgb(world,renderer,standard),"Standard display");
    check(show(View::front,Rendering::standard,true) == decode_jpeg(render_jpeg(world,renderer,standard),{160,120}),
          "Standard replay skipped the JPEG seen by the policy");
    for (auto view : {View::follow,View::overhead,View::rear})
        check(show(view,Rendering::picar,true) == show(view,Rendering::standard),"Rendering reached another view");
}
}

int main(int, char** argv) {
    try {
        const auto config = read_json(argv[1]);
        const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]));
        const auto renderer = make_renderer("software",1);
        exposure();
        calibration(config,assets,*renderer);
        capture_identity(config,assets,*renderer);
        recordings(config,assets,*renderer);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
