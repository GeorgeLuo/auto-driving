#include "lab/views.hpp"
#include "server/protocol.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
// Display geometry only. Dimensions are in the deck frame, facing local -Z.
std::shared_ptr<const Asset> car(double scale, double lift, double pitch,
                                 double steering, bool reverse) {
    const Material paint{{196,207,205},{},.48}, trim{{29,36,43},{},.18}, glass{{48,73,89},{},.82};
    const Material rubber{{21,22,24},{}}, alloy{{175,186,191},{},.56};
    const Material white{{244,251,255},{},0,1}, red{{246,44,33},{},0,1};
    auto asset = std::make_shared<Asset>();
    asset->visuals.reserve(74);
    const double c = std::cos(pitch), s = std::sin(pitch);
    auto add = [&](const Material& material, Vec3 base, Vec3 size, double bevel = 0.) -> VisualPart& {
        auto& part = asset->visuals.emplace_back();
        part.offset = {scale*base.x, lift+scale*(c*base.y-s*base.z), scale*(s*base.y+c*base.z)};
        part.width = scale*size.x;
        part.height = scale*size.y;
        part.depth = scale*size.z;
        part.pitch = pitch;
        part.edge_radius = scale*bevel;
        part.embedded_material = material;
        return part;
    };

    // Join two chamfered outlines. The belt, glazing and roof each taper in
    // both directions, including the raked windscreen and rear hatch.
    struct Section { double y; std::array<Vec,8> corners; };
    auto panel = [](double y, double w, double f, double b, double cut, double taper = 0.) {
        const double n = w-taper;
        return Section{y,{{{-n+cut,f},{n-cut,f},{n,f+cut},{w,b-cut},
                           {w-cut,b},{-w+cut,b},{-w,b-cut},{-n,f+cut}}}};
    };
    auto shell = [&](const Material& material, const Section& bottom, const Section& top) {
        auto mesh = std::make_shared<TriangleMesh>();
        mesh->positions.reserve(16);
        mesh->triangles.reserve(28);
        for (const Section* ring : {&bottom,&top})
            for (Vec p : ring->corners)
                mesh->positions.push_back({scale*p.x,scale*ring->y,scale*p.z});
        for (uint32_t i=0;i<8;++i) {
            uint32_t j = (i+1)%8;
            mesh->triangles.push_back({i,i+8,j+8});
            mesh->triangles.push_back({i,j+8,j});
            if (i>0 && i<7) {
                mesh->triangles.push_back({0,i,j});
                mesh->triangles.push_back({8,j+8,i+8});
            }
        }
        auto& part = add(material,{},{});
        part.shape = Shape::mesh;
        part.mesh = std::move(mesh);
    };

    // Narrow undertray and short sills leave the front wheel wells open at full lock.
    add(trim, {0,.025,0}, {.098,.092,.440}, .009);
    add(trim, {0,.027,0}, {.278,.019,.163}, .006);
    add(paint,{0,.044,0}, {.274,.073,.164}, .007);
    shell(paint, panel(.114,.147,-.226,.226,.021,.013), panel(.137,.132,-.206,.211,.018,.004));
    shell(trim, panel(.136,.125,-.142,.176,.017), panel(.144,.120,-.130,.165,.016));
    shell(glass, panel(.143,.119,-.129,.164,.017), panel(.201,.107,-.060,.098,.011));
    shell(paint, panel(.198,.113,-.068,.119,.013), panel(.211,.099,-.055,.109,.011));
    for (double end : {-1.,1.}) {
        // Wrap the bumper around the same corners that meet a slalom foot.
        // The inner edge clears the swept front tires even at full lock.
        auto bumper = [&](double y, double inset) {
            const double l = body_half_length-inset;
            const double w = body_half_width-inset;
            Section ring{y,{{{-w+.002,.203},{w-.002,.203},{w-.004,l-.018},{w-.012,l-.009},
                             {.136,l},{-.136,l},{-w+.012,l-.009},{-w+.004,l-.018}}}};
            for (auto& p : ring.corners) p = {p.x*end,p.z*end};
            return ring;
        };
        shell(trim,bumper(.029,.003),bumper(.053,0));
        shell(paint,bumper(.053,.006),bumper(.115,.009));
        add(trim, {0,.079,end*.228}, {.222,.032,.012}, .004);
    }
    add(trim,{0,.195,.111}, {.203,.009,.042}, .003);
    add(trim,{0,.044,-.228}, {.135,.022,.013}, .004);
    add(trim,{0,.048,.229}, {.074,.027,.006}, .002);
    add(alloy,{0,.052,.232}, {.061,.019,.005}, .002);

    for (double side : {-1.,1.}) {
        add(trim,{side*.118,.143,.028}, {.010,.057,.014}, .002).roll = side*.204;
        add(trim,{side*.138,.093,.043}, {.006,.006,.031}, .002);
        add(trim,{side*.136,.144,-.078}, {.045,.010,.014}, .003);
        add(trim,{side*.148,.148,-.078}, {.040,.023,.028}, .009);
        add(alloy,{side*.148,.152,-.064}, {.029,.014,.003}, .001);
        add(white,{side*.076,.089,-.233}, {.060,.014,.004});
        add(red,{side*.089,.086,.233}, {.036,.018,.004});
        add(reverse ? white : red,{side*.050,.086,.233}, {.036,.018,.004});
    }

    constexpr double tire_radius = .056;
    for (bool front : {true,false}) {
        // The tire sweeps at most hypot(.056,.019) from its steering axis.
        const double half_track = front ? .1105 : .136, z = front ? -.143 : .145;
        const double half = front ? .019 : .026;
        auto& axle = add(trim,{half_track,tire_radius,z},{.028,2*half_track,.028});
        axle.shape = Shape::cylinder;
        axle.roll = pi/2;

        // Each cylinder starts at its +X cap. Orient the axis after steering
        // and deck pitch so both rims stay centered on their wheel hubs.
        const double turn = front ? steering : 0;
        const double u = std::cos(turn), v = std::sin(turn);
        const double yaw = std::atan2(c*v,u), roll = pi/2+std::asin(s*v);
        for (double side : {-1.,1.}) {
            auto wheel = [&](const Material& finish, double radius, double depth,
                             double dy = 0., double dz = 0.) {
                Vec3 cap{side*half_track+depth*u+dz*v,tire_radius+dy,z-depth*v+dz*u};
                auto& part = add(finish,cap,{2*radius,2*depth,2*radius});
                part.shape = Shape::cylinder;
                part.pitch = 0;
                part.rotation = yaw;
                part.roll = roll;
            };
            wheel(rubber,tire_radius,half);
            wheel(trim,.050,half+.002);
            wheel(alloy,.038,half+.004);
            wheel(trim,.009,half+.006);
            wheel(alloy,.005,half+.007);
            for (int i=0;i<5;++i) {
                double a = i*2*pi/5;
                wheel(trim,.011,half+.005,.022*std::cos(a),.022*std::sin(a));
            }
        }
    }
    return asset;
}

CameraPose spectator(const Map& map, VehiclePose pose, View view, double scale, double lift) {
    const auto p = pose.position;
    // Keep the model proportional to the same body used for clearance,
    // including the small car in Room 06. Only the clipping planes adapt.
    const double near_plane = std::min(.01,.01*scale);
    const double far_plane = std::max(30.,10*scale);
    if (view == View::overhead)
        return {{p.x,3.6*scale+lift,p.z}, {0,-1}, {pi/2,55,near_plane,far_plane}};
    auto d = pose.direction;
    const bool preview = view == View::preview;
    if (preview) d = rotate(d,std::cos(.72),std::sin(.72));
    // Retract the boom against the same swept footprints as the chaser.
    double length = (preview ? .82 : .93)*scale;
    auto back = step_vehicle({p,d}, {false,true,0,1}, {length,1,.12*scale,0}, map);
    double arm = std::hypot(back.position.x-p.x, back.position.z-p.z);
    // Rise above the car when backing up to a wall. A fixed angle at the
    // shortened distance would clip the rear bumper out of the frame.
    double extension = std::clamp((arm/scale-.14)/.79,0.,1.);
    double height = (preview ? .42 : 1.24-.53*extension)*scale;
    double ahead = (preview ? .045 : .12+.22*extension)*scale;
    double pitch = std::atan2(height - .09*scale, arm + ahead);
    return {{back.position.x,height+lift,back.position.z},d,{pitch,preview ? 35. : 55.,near_plane,far_plane}};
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
    }
    ready_.notify_one();
    thread_.join();
}

void Views::request(const World& world, View view, int width, int height, uint64_t available_us) {
    const auto& config = world.configuration;
    auto state = world.fidelity_state();
    auto applied = world.applied_input();
    Job job{{config.map,world.frame,view,{width,height ? height : width*3/4},{},available_us},world.camera_pose(),world.pose,
            config.vehicle.radius,applied.steering*config.vehicle.max_steering_angle,
            state.lift,state.pitch_up,applied.reverse,config.camera_sampler};
    {
        std::lock_guard<std::mutex> guard(mutex_);
        pending_ = std::move(job);
    }
    ready_.notify_one();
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
            lock.unlock();
            auto frame = render(std::move(job));
            lock.lock();
            complete_ = std::move(frame);
        }
    } catch (...) {
        std::lock_guard<std::mutex> guard(mutex_);
        failure_ = std::current_exception();
    }
}

CameraFrame Views::render(Job job) const {
    auto& frame = job.frame;
    auto scene = frame.map;
    if (frame.view == View::rear) {
        auto& d = job.camera.direction;
        d = {-d.x,-d.z};
        job.camera.projection.pitch_down += 2*job.pitch;
    } else if (frame.view != View::front) {
        auto copy = std::make_shared<Map>(*scene);
        const auto d = job.pose.direction;
        double scale = job.radius/body_radius;
        job.camera = spectator(*copy,job.pose,frame.view,scale,job.lift);
        auto model = car(scale,job.lift,job.pitch,job.steering,job.reverse);
        copy->objects.push_back({"chaser",{job.pose.position,-pi/2-std::atan2(d.z,d.x)},
                                 std::move(model),{},{}});
        // Observer views have their own lighting budget. No mutation of the
        // immutable world, camera extrinsics or any sensor pixel.
        for (auto& light : copy->light.directionals) light.shadow_softness = 0;
        scene = std::move(copy);
    }
    const auto& sampler = frame.view == View::front || frame.view == View::rear
                        ? *job.sampler : observer_;
    frame.rgb = render_rgb(*renderer_,scene,job.camera,frame.size,sampler);
    return std::move(frame);
}
}
