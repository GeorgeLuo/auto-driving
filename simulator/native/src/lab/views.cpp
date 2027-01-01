#include "lab/views.hpp"
#include "lab/images.hpp"
#include "sensor/jpeg.hpp"
#include "lab/survey.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
// Observer-only open-wheel buggy. Dimensions are in the reference deck frame,
// with the nose at -Z. Primitives keep the moving model out of mesh compilation.
std::shared_ptr<const Asset> car(double scale, double lift, double pitch,
                                 double steering, bool reverse, const CameraPose& sensor) {
    const Material shell{{209,217,219},{},.42}, graphite{{47,53,60},{},.22};
    const Material rubber{{24,25,28},{}}, alloy{{153,164,170},{},.64};
    const Material amber{{249,166,40},{},.30}, glass{{32,65,87},{},.94};
    const Material white{{244,251,255},{},0,1}, red{{248,43,26},{},0,1};
    auto asset = std::make_shared<Asset>();
    asset->visuals.reserve(76);
    const double c = std::cos(pitch), s = std::sin(pitch);
    auto part = [&](const Material& material, Vec3 base, Vec3 size, double bevel = 0.) -> VisualPart& {
        auto& v = asset->visuals.emplace_back();
        v.offset = {scale*base.x,lift+scale*base.y,scale*base.z};
        v.width = scale*size.x;
        v.height = scale*size.y;
        v.depth = scale*size.z;
        v.edge_radius = scale*bevel;
        v.embedded_material = material;
        return v;
    };
    auto deck = [&](const Material& material, Vec3 base, Vec3 size, double bevel = 0.) -> VisualPart& {
        auto& v = part(material,{base.x,c*base.y-s*base.z,s*base.y+c*base.z},size,bevel);
        v.pitch = pitch;
        return v;
    };
    // Lower links and dampers run from their chassis pickups to the hubs.
    auto rod = [&](const Material& material, Vec3 a, Vec3 b, double diameter) {
        double dx = b.x-a.x, dy = b.y-a.y, dz = b.z-a.z;
        double yz = std::hypot(dy,dz);
        auto& v = deck(material,a,{diameter,std::hypot(dx,yz),diameter});
        v.shape = Shape::cylinder;
        v.roll = -std::atan2(dx,yz);
        v.pitch += std::atan2(dz,dy);
    };

    // Split nose with an open optical path. Narrow spars clear the swept
    // tires. A strapped battery and finned speed controller sit on the tray.
    deck(graphite,{0,.026,.087},{.176,.037,.166},.006);
    deck(shell,{-.049,.062,.075},{.064,.039,.129},.007);
    deck(amber,{-.049,.063,.072},{.067,.041,.022},.003);
    deck(graphite,{.049,.063,.078},{.064,.035,.100},.004);
    for (int i=0;i<4;++i) deck(alloy,{.049,.098,.043+.021*i},{.055,.009,.009},.002);

    // The contact model keeps both ends at a fixed horizontal reach on a
    // ramp. Seat each bumper assembly against that plane at its leading edge.
    auto bumper = [&](const Material& material, Vec3 base, Vec3 size, double bevel) {
        const double end = std::copysign(body_half_length,base.z);
        const double edge_y = end*s > 0 ? .077 : .028;
        deck(material,base,size,bevel).offset.z += scale*((1-c)*end-s*edge_y);
    };
    bumper(graphite,{0,.028,.218},{.206,.036,.034},.006);
    bumper(reverse ? white : red,{0,.064,.230},{.070,.013,.010},.003);

    // High-contrast rear wing and end plates, with twin uprights rooted in
    // the rear crossmember. The high side leaves the reverse lamp visible.
    deck(shell,{0,.123,.180},{.218,.016,.043},.005);
    deck(graphite,{0,.139,.195},{.214,.007,.012},.002);
    for (double side : {-1.,1.}) {
        deck(graphite,{side*.032,.029,.002},{.026,.033,.432},.004);
        deck(shell,{side*.024,.050,-.102},{.040,.034,.188},.007).pitch -= .16;
        bumper(graphite,{side*.068,.028,-.218},{.112,.036,.034},.006);
        bumper(white,{side*.072,.064,-.230},{.048,.013,.010},.003);
        deck(graphite,{side*.048,.045,.167},{.015,.081,.028},.003);
        deck(amber,{side*.111,.123,.180},{.010,.028,.052},.003);
        bumper(red,{side*.078,.064,.230},{.034,.013,.010},.004);
    }

    for (bool front : {true,false}) {
        const double track = front ? .108 : .133, z = front ? -.139 : .131;
        const double radius = front ? .055 : .060, half = front ? .026 : .0345;
        // A positive command turns the nose towards -X. Compose steering
        // with deck pitch, then orient the cylinder from its +X cap to -X.
        const double turn = front ? steering : 0;
        const double u = std::cos(turn), v = std::sin(turn);
        const double yaw = std::atan2(c*v,u), roll = pi/2+std::asin(s*v);
        for (double side : {-1.,1.}) {
            const Vec3 hub{side*track,radius,z};
            const Vec3 knuckle{side*(front ? .079 : .097),radius,z};
            rod(graphite,{side*.030,.038,z+.044},hub,.016);
            rod(alloy,hub,{side*.032,.100,z},.012);
            rod(amber,knuckle,{side*.033,.103,z},.019);
            deck(graphite,{side*.032,.061,z},{.021,.047,.023},.003);

            auto wheel = [&](const Material& finish, double r, double width) {
                Vec3 cap{hub.x+width*u,radius,z-width*v};
                auto& tire = deck(finish,cap,{2*r,2*width,2*r});
                tire.shape = Shape::cylinder;
                tire.pitch = 0;
                tire.rotation = yaw;
                tire.roll = roll;
            };
            // The front tread sweeps hypot(.055,.026) about each kingpin.
            wheel(rubber,radius-.002,half);
            wheel(graphite,radius-.001,half*.70);
            wheel(rubber,radius,half*.17);
            wheel(alloy,.036,half+.0006);
            wheel(graphite,.029,half+.001);
            wheel(amber,.012,half+.0015);
        }
    }

    // The lens pivots directly above the pose origin. Preserve its absolute
    // height above the deck even for the small car with a tall mast.
    const double lens = (sensor.position.y-lift)/scale;
    const double low = std::min(.050,lens), span = std::abs(lens-.050)+.004;
    for (double side : {-1.,1.})
        part(graphite,{side*.017,low,.018},{.009,span,.012},.002);
    part(alloy,{0,low,.018},{.013,span,.007});
    if (span > .2) part(amber,{0,low+span*.55,.018},{.046,.012,.015},.002);
    const double base = std::max(0.,lens-.026);
    part(graphite,{0,base,.018},{.050,lens-base+.011,.023},.003);
    part(amber,{0,base,.030},{.042,.006,.007},.002);
    const double down = sensor.projection.pitch_down;
    auto barrel = [&](const Material& material, double distance, double radius, double length) {
        auto& v = part(material,{0,lens+distance*std::sin(down),distance*std::cos(down)},
                       {2*radius,length,2*radius});
        v.shape = Shape::cylinder;
        v.pitch = pi/2-down;
    };
    barrel(graphite,.003,.009,.005);
    barrel(alloy,.001,.0105,.002);
    barrel(glass,0,.0075,.001);
    return asset;
}

// Clip the horizontal observer boom to a padded footprint. Overhangs
// constrain its height separately.
double entry(const Solid& solid, Vec origin, Vec ray, double pad) {
    const Vec delta{origin.x-solid.pose.position.x,origin.z-solid.pose.position.z};
    if (solid.shape.circular) return ray_entry(delta,ray,solid.shape,pad);
    const double c = std::cos(solid.pose.rotation), s = -std::sin(solid.pose.rotation);
    return ray_entry(rotate(delta,c,s),rotate(ray,c,s),solid.shape,pad);
}

CameraPose spectator(const Map& map, VehiclePose pose, View view, double scale, double lift, double lens_y) {
    const auto p = pose.position;
    const bool preview = view == View::preview, overhead = view == View::overhead;
    // Look back at the nose and lens for the three-quarter menu view.
    Vec d = overhead ? Vec{0,-1} : pose.direction;
    if (preview) d = rotate(d,std::cos(2.42),std::sin(2.42));
    const Vec back{-d.x,-d.z};
    const double top = std::max(body_shell_height*scale,lens_y-lift+camera_cap*scale);
    const double pad = .034*scale;
    const double length = preview ? .81*scale+.5*(top-body_shell_height*scale) : .82*scale;
    double arm = overhead ? 0 : length;
    auto boundary = [&](double x, double dx, double extent) {
        if (std::abs(dx) > 1e-12)
            arm = std::min(arm,(std::copysign(extent/2-pad,dx)-x)/dx);
    };
    boundary(p.x,back.x,map.columns);
    boundary(p.z,back.z,map.rows);
    arm = std::max(0.,arm);
    for_each_solid(map,[&](const auto&, const Solid& solid) {
        if (arm > 0 && solid.bottom < lift+top && solid.top > lift+.05*scale)
            arm = std::min(arm,entry(solid,p,back,pad));
    });

    // Pull up at a wall, but stay below shelves all the way from eye to
    // vehicle. Check only the remaining arm so a shelf behind a wall is inert.
    const double extension = arm/length;
    double height = overhead ? 3.6*scale : ((preview ? .36 : .60)+.90*(1-extension))*scale;
    height = std::max(height,top+.06*scale);
    for_each_solid(map,[&](const auto&, const Solid& solid) {
        const double ceiling = solid.bottom-lift;
        if (solid.bottom >= lift+top && ceiling < height+pad && entry(solid,p,back,pad) <= arm)
            height = std::min(height,ceiling-std::min(pad,(ceiling-top)/2));
    });

    // Fit the car even with a short arm under a low ceiling. Follow looks
    // ahead down the course, overhead stays north-up and centred.
    const double span = preview || overhead ? std::hypot(body_half_length,body_half_width) : body_half_length;
    const double high = std::atan2(height,arm-span*scale);
    const double low = std::atan2(std::max(0.,height-top),arm+span*scale);
    const double half_fov = std::max((preview ? 18. : 27.5)*pi/180,(high-low)/2+.04);
    const double ahead = preview ? 0 : .22*extension*scale;
    const double target = preview ? std::max(.085*scale,.4*top) : .09*scale;
    const double pitch = overhead ? pi/2 : std::clamp(std::atan2(height-target,arm+ahead),
                                                      high-half_fov+.03,low+half_fov-.03);
    const double near_plane = std::min(.01,.01*scale), far_plane = std::max(30.,10*scale);
    return {{p.x+arm*back.x,height+lift,p.z+arm*back.z},d,
            {pitch,half_fov*360/pi,near_plane,far_plane}};
}
}

Views::Views(std::unique_ptr<Renderer> renderer)
    : renderer_(std::move(renderer)) {
    if (!renderer_) throw std::invalid_argument("Views require a renderer");
    thread_ = std::thread(&Views::run,this);
}

Views::~Views() {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        stopping_ = true;
        obsolete_ = true;
    }
    ready_.notify_one();
    thread_.join();
}

void Views::request(const World& world, View view, int width, int height, uint64_t available_us,
                    Rendering rendering, double quality, bool tape_camera) {
    const auto& config = world.configuration;
    auto state = world.fidelity_state();
    auto applied = world.applied_input();
    if (view != View::front) rendering = Rendering::standard;
    const bool picar = photographic(rendering);
    Job job{{config.map,world.frame,view,{width,height ? height : width*3/4},{},available_us,
             world.epoch,config.document.at("scenarioId"),world.revision,world.simulation_time,
             world.pose,world.camera_pose(),rendering,(picar || (view == View::front && tape_camera)) ? quality : 0,
             world.object_motion().revision},
            config.vehicle.radius,applied.steering*config.vehicle.max_steering_angle,
            state.lift,state.pitch_up,applied.reverse,config.camera_sampler,picar ? world.exposure() : Exposure{}};
    {
        std::lock_guard<std::mutex> guard(mutex_);
        pending_ = std::move(job);
    }
    ready_.notify_one();
}

void Views::discard() {
    std::lock_guard<std::mutex> guard(mutex_);
    pending_.reset();
    complete_.reset();
    obsolete_ = true;
}

std::optional<CameraFrame> Views::take() {
    std::lock_guard<std::mutex> guard(mutex_);
    if (failure_) std::rethrow_exception(failure_);
    return std::exchange(complete_,std::nullopt);
}

void Views::run() {
    try {
        while (true) {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock,[&]{ return pending_ || stopping_; });
            if (stopping_) return;
            auto job = std::move(*pending_);
            pending_.reset();
            obsolete_ = false;
            lock.unlock();
            auto frame = render(std::move(job));
            lock.lock();
            if (!obsolete_) complete_ = std::move(frame);
        }
    } catch (...) {
        std::lock_guard<std::mutex> guard(mutex_);
        failure_ = std::current_exception();
    }
}

std::optional<CameraFrame> Views::render(Job job) const {
    auto& frame = job.frame;
    auto scene = frame.map;
    if (frame.view == View::rear) {
        auto& d = frame.camera.direction;
        d = {-d.x,-d.z};
        frame.camera.projection.pitch_down += 2*job.pitch;
    } else if (frame.view != View::front) {
        auto copy = std::make_shared<Map>(*scene);
        const auto d = frame.pose.direction;
        double scale = job.radius/body_radius;
        auto model = car(scale,job.lift,job.pitch,job.steering,job.reverse,frame.camera);
        frame.camera = spectator(*copy,frame.pose,frame.view,scale,job.lift,frame.camera.position.y);
        copy->objects.push_back({"chaser",{frame.pose.position,-pi/2-std::atan2(d.z,d.x)},
                                 std::move(model),{},{}});
        // Observer views have their own lighting budget. No mutation of the
        // immutable world, camera extrinsics or any sensor pixel.
        for (auto& light : copy->light.directionals) light.shadow_softness = 0;
        scene = std::move(copy);
    }
    const auto& sampler = frame.view == View::front || frame.view == View::rear
                        ? *job.sampler : observer_;
    const bool picar = photographic(frame.rendering);
    frame.camera.projection.set_rendering(frame.rendering);
    auto linear = renderer_->render_preview(scene,frame.camera,frame.size,obsolete_);
    if (obsolete_) return std::nullopt;
    if (!linear) throw std::runtime_error("Missing display frame");
    frame.rgb = picar ? develop_picar(*linear,job.exposure) : sampler.apply(*linear,frame.size);
    if (frame.jpeg_quality > 0)
        frame.rgb = decode_jpeg(encode_jpeg(frame.rgb,frame.size,frame.jpeg_quality),frame.size);
    return std::move(frame);
}
}
