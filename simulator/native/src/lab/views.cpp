#include "lab/views.hpp"
#include "server/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
// Display geometry only. The car faces local -Z. Rotate the base of each
// primitive with the deck so the wheels and body share its pitch.
using Color = std::array<int,3>;
std::shared_ptr<const Asset> car(double scale, double lift, double pitch,
                                 double steering, bool reverse) {
    auto asset = std::make_shared<Asset>();
    constexpr Color paint{29,211,187}, trim{24,34,44}, glass{37,62,85};
    constexpr Color stripe{254,196,61}, rubber{21,23,29}, white{248,252,247};
    auto add = [&](Color color, Vec3 p, Vec3 size, double rake = 0., double turn = 0.,
                   Shape shape = Shape::box, double roll = 0.) {
        VisualPart part;
        const double c = std::cos(pitch), s = std::sin(pitch);
        part.offset = {scale*p.x, lift+scale*(c*p.y-s*p.z), scale*(s*p.y+c*p.z)};
        part.width = scale*size.x;
        part.height = scale*size.y;
        part.depth = scale*size.z;
        part.pitch = pitch + rake;
        part.rotation = turn;
        part.roll = roll;
        part.shape = shape;
        part.embedded_material = Material{color,{}};
        asset->visuals.push_back(std::move(part));
    };
    add(trim, {0,.034,0}, {.247,.050,.446});
    add(paint, {0,.075,0}, {.254,.058,.435});
    add(glass, {0,.13,.008}, {.210,.066,.182});
    add(trim, {0,.13,.034}, {.214,.066,.014});
    add(glass, {0,.131,-.116}, {.211,.076,.012}, .54);
    add(glass, {0,.135,.122}, {.211,.071,.012}, -.43);
    add(paint, {0,.196,.012}, {.223,.012,.183});
    add(stripe, {-.04,.208,.012}, {.043,.002,.183});
    add(stripe, {-.04,.133,-.164}, {.043,.002,.105});
    add(trim, {-.003,.208,.012}, {.012,.002,.183});
    add(trim, {-.003,.133,-.164}, {.012,.002,.105});
    add(trim, {0,.155,.196}, {.285,.013,.055}, -.12);
    add(trim, {0,.055,.221}, {.265,.039,.022});
    add(white, {0,.072,.233}, {.06,.022,.003});
    add(trim, {0,.113,.219}, {.056,.004,.004});
    for (double side : {-1.,1.}) {
        add(stripe, {side*.127,.08,0}, {.002,.012,.142});
        add(trim, {side*.127,.114,.008}, {.004,.006,.024});
        add(trim, {side*.083,.13,.191}, {.015,.03,.03});
        add(reverse ? white : Color{255,63,46}, {side*.084,.099,.218}, {.073,.025,.012});
        add(white, {side*.084,.088,-.221}, {.074,.032,.011});
        for (double z : {-.135,.135}) {
            double angle = z < 0 ? steering : 0;
            auto wheel = [&](Color color, double radius, double depth) {
                double x = side*.137+depth*std::cos(angle);
                add(color, {x,.063,z-depth*std::sin(angle)}, {2*radius,2*depth,2*radius},
                    0,angle,Shape::cylinder,pi/2);
            };
            wheel(rubber,.063,.027);
            wheel(stripe,.042,.029);
            wheel(trim,.031,.030);
            wheel(white,.009,.032);
        }
    }
    return asset;
}

CameraPose spectator(const Map& map, VehiclePose pose, View view, double scale, double lift) {
    const auto p = pose.position;
    if (view == View::overhead)
        return {{p.x,3.6*scale+lift,p.z}, {0,-1}, {pi/2,55,.01,20}};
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
    return {{back.position.x,height+lift,back.position.z},d,{pitch,preview ? 35. : 55.,.01,30}};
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
        double scale = std::clamp(job.radius/.26,.32,1.25);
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
