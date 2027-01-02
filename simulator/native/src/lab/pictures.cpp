#include "lab/pictures.hpp"
#include "lab/plan_drawing.hpp"
#include "sensor/camera.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace sim::lab {
namespace {
std::optional<DecodedImage> photograph(const Renderer& renderer, std::shared_ptr<const Map> map, const CameraPose& camera,
                                       ImageSize size, const std::atomic_bool& obsolete) {
    const auto linear = renderer.render_preview(map,camera,size,obsolete);
    if (!linear || obsolete) return std::nullopt;
    return DecodedImage{size,CameraSampler({0,0}).apply(*linear,size)};
}

// What a plan shows of an object, or nothing if all of it hangs above. Parts
// up there stay if they cover only the object itself, like the shade of a lamp.
std::shared_ptr<const Asset> below_cut(const std::shared_ptr<const Asset>& asset, double& top) {
    const auto box = object_box(*asset);
    if (hangs(box)) return nullptr;
    auto covers_more = [&](const VisualPart& part) {
        constexpr double margin = .25;
        const auto own = part_box(part);
        const bool more = hangs(own) && (own.low.x < box.low.x-margin || own.high.x > box.high.x+margin ||
                                         own.low.z < box.low.z-margin || own.high.z > box.high.z+margin);
        if (!more) top = std::max(top,own.high.y);
        return more;
    };
    std::vector<VisualPart> visible;
    for (const auto& part : asset->visuals) if (!covers_more(part)) visible.push_back(part);
    if (visible.size() == asset->visuals.size()) return asset;
    auto copy = std::make_shared<Asset>(*asset);
    copy->visuals = std::move(visible);
    return copy;
}

// Lines at round distances that stay apart in the picture.
double grid_step(double scale) {
    for (double step : {.25,.5,1.,2.,5.,10.,20.,50.,100.}) if (step*scale >= 44) return step;
    return 200;
}
}

PlanView room_view(const Map& map, ImageSize size) {
    const double margin = 1.12, aspect = double(size.width)/size.height;
    return {{},margin*std::max(map.columns,map.rows*aspect)};
}

std::optional<DecodedImage> plan_picture(const Renderer& renderer, const Map& map, PlanView view, ImageSize size,
                                         const std::atomic_bool& obsolete) {
    auto scene = std::make_shared<Map>(map);
    std::map<const Asset*,std::shared_ptr<const Asset>> cut;
    double top = 0;
    auto& objects = scene->objects;
    for (auto& object : objects) {
        const auto [found,added] = cut.try_emplace(object.asset.get());
        if (added) found->second = below_cut(object.asset,top);
        object.asset = found->second;
    }
    objects.erase(std::remove_if(objects.begin(),objects.end(),[](const auto& object) { return !object.asset; }),objects.end());
    scene->materials.at("sky").base_color = {10,10,10};
    for (auto& light : scene->light.directionals) light.shadow_strength = 0;
    for (auto& light : scene->light.points) light.shadow_strength = 0;
    // From this far up, even the top of a wall covers little else.
    const double height = std::max(40*view.width,20*top), half = view.width*size.height/size.width/2;
    return photograph(renderer,std::move(scene),
        {{view.center.x,height,view.center.z},{0,-1},{pi/2,std::atan(half/height)*360/pi,height-top-.01,height+1}},size,obsolete);
}

DecodedImage labelled_plan(const Renderer& renderer, const Configuration& configuration, int width) {
    const auto& map = *configuration.map;
    const auto& start = configuration.document.at("spawn");
    const double heading = start.at("headingRadians").get<double>();
    const VehiclePose pose{{start.at("x").get<double>(),start.at("z").get<double>()},{std::cos(heading),std::sin(heading)}};
    const ImageSize size{width,std::clamp(int(width*map.rows/map.columns),width/3,2*width)};
    const auto view = room_view(map,size);
    static const std::atomic_bool keep{false};
    auto picture = *plan_picture(renderer,map,view,size,keep);
    for (auto& channel : picture.rgb) channel = static_cast<unsigned char>(channel*7/10); // so that lines stand out
    PlanDrawing plan(view,std::move(picture));

    const double step = grid_step(plan.scale());
    const auto low = plan.place({-map.columns/2,-map.rows/2}), high = plan.place({map.columns/2,map.rows/2});
    for (int i=int(std::ceil(-map.columns/2/step));i*step<=map.columns/2;++i) {
        const auto at = plan.place({i*step,0});
        plan.stroke({{at.x,low.z},{at.x,high.z}},1,tones::light,i ? .14 : .3);
        const auto text = field_number(i*step);
        plan.text({at.x-PlanDrawing::measure(text,12)/2.,3},text,12,tones::grey);
    }
    for (int i=int(std::ceil(-map.rows/2/step));i*step<=map.rows/2;++i) {
        const auto at = plan.place({0,i*step});
        plan.stroke({{low.x,at.z},{high.x,at.z}},1,tones::light,i ? .14 : .3);
        const auto text = field_number(i*step);
        plan.text({4,at.z-6},text,12,tones::grey);
    }
    plan.text({size.width-14.,3},"X",12,tones::gold);
    plan.text({4,size.height-16.},"Z",12,tones::gold);

    const auto band = body_band(pose,configuration.vehicle,map);
    for (bool blocking : {false,true})
        for_each_solid(map,[&](const ObjectInstance&, const Solid& solid) {
            if (intersects(solid,band) != blocking) return;
            std::vector<Vec> outline;
            if (solid.shape.circular) {
                for (int i=0;i<=32;++i) {
                    const Vec p = rotate({solid.shape.width/2,0},std::cos(i*pi/16),std::sin(i*pi/16));
                    outline.push_back(plan.place({solid.pose.position.x+p.x,solid.pose.position.z+p.z}));
                }
            } else {
                const double x = solid.shape.width/2, z = solid.shape.depth/2;
                const double c = std::cos(solid.pose.rotation), s = std::sin(solid.pose.rotation);
                for (const Vec corner : {Vec{-x,-z},{x,-z},{x,z},{-x,z},{-x,-z}}) {
                    const Vec p = rotate(corner,c,s);
                    outline.push_back(plan.place({solid.pose.position.x+p.x,solid.pose.position.z+p.z}));
                }
            }
            if (blocking) plan.stroke(outline,3.6,{10,10,10},.5);
            plan.stroke(outline,blocking ? 1.4 : 1,tones::light,blocking ? .95 : .4);
        });
    bool fits = true;
    try { validate_vehicle_pose(pose,configuration.vehicle,map); } catch (const PoseConflict&) { fits = false; }
    for (const auto& line : plan.car(pose,configuration.vehicle.radius/body_radius)) {
        plan.stroke(line,5,{10,10,10},.7);
        plan.stroke(line,2.4,fits ? tones::gold : tones::coral);
    }

    // Names where they have room. The report lists every object.
    struct Label { Vec low, high; };
    std::vector<Label> taken;
    for (const auto& placed : placed_objects(configuration.document,map)) {
        if (hangs(placed.box) || placed.object->id.empty()) continue;
        const auto& name = placed.object->id;
        const auto corners = placed.corners();
        const auto at = plan.place({(corners[0].x+corners[2].x)/2,(corners[0].z+corners[2].z)/2});
        if (name.size() > std::size_t(size.width)) continue;
        const double half = PlanDrawing::measure(name,12)/2.+4;
        if (half*2 > size.width) continue;
        const double x = std::clamp(at.x,half,size.width-half), y = std::clamp(at.z,10.,size.height-10.);
        const Label label{{x-half,y-9},{x+half,y+9}};
        if (std::any_of(taken.begin(),taken.end(),[&](const Label& other) {
                return label.low.x < other.high.x && other.low.x < label.high.x && label.low.z < other.high.z && other.low.z < label.high.z;
            })) continue;
        taken.push_back(label);
        plan.shade(label.low,label.high,{10,10,10},.62);
        plan.text({x-half+4,y-5},name,12,tones::light);
    }
    return plan.finish();
}

std::optional<DecodedImage> material_picture(const Renderer& renderer, const AssetCatalog& assets, const std::string& name,
                                             ImageSize size, const std::atomic_bool& obsolete) {
    const Map map{100,100,{},assets.materials,name,{}};
    return plan_picture(renderer,map,{{},1.2},size,obsolete);
}

PictureList::PictureList(std::vector<std::string> names, Make make)
    : thread_([this,names=std::move(names),make=std::move(make)] {
        for (const auto& name : names) {
            if (stop_) break;
            std::optional<DecodedImage> picture;
            // A file that does not load has no picture. Choosing it tells why.
            try { picture = make(name,stop_); } catch (const std::exception&) {}
            std::lock_guard<std::mutex> guard(mutex_);
            if (picture) finished_.emplace_back(name,std::move(*picture));
        }
        std::lock_guard<std::mutex> guard(mutex_);
        working_ = false;
    }) {}

PictureList::~PictureList() {
    stop_ = true;
    thread_.join();
}

std::vector<std::pair<std::string,DecodedImage>> PictureList::take() {
    std::lock_guard<std::mutex> guard(mutex_);
    return std::exchange(finished_,{});
}

bool PictureList::busy() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return working_ || !finished_.empty();
}

std::optional<DecodedImage> object_picture(const Renderer& renderer, const AssetCatalog& assets, const std::string& name,
                                           ImageSize size, const std::atomic_bool& obsolete) {
    const auto& asset = assets.objects.at(name);
    const auto box = object_box(*asset);
    const Vec3 middle{(box.low.x+box.high.x)/2,(box.low.y+box.high.y)/2,(box.low.z+box.high.z)/2};
    const Vec3 half{(box.high.x-box.low.x)/2,(box.high.y-box.low.y)/2,(box.high.z-box.low.z)/2};
    const double radius = std::max(.01,std::sqrt(half.x*half.x+half.y*half.y+half.z*half.z));
    auto map = std::make_shared<Map>(Map{400*radius,400*radius,{{name,{{},0},asset,{},{}}},assets.materials,"floor",{}});
    auto& floor = map->materials.at("floor");
    floor = {{58,58,58},{}};
    map->light.directionals = {DirectionalLight{{.55,1,.8},.6,.02,.75}};
    map->light.ambient = .55;
    map->light.contact_strength = .5;
    // Look at a flat object, such as a rug, more from above.
    const double pitch = half.y < .15*std::max(half.x,half.z) ? .95 : .42, turned = -.55, field = 30;
    const Vec ahead{std::sin(turned),-std::cos(turned)};
    const double distance = 1.02*radius/std::sin(field*pi/360);
    const CameraPose camera{{middle.x-distance*std::cos(pitch)*ahead.x,middle.y+distance*std::sin(pitch),
                             middle.z-distance*std::cos(pitch)*ahead.z},ahead,{pitch,field,.01*radius,600*radius}};
    return photograph(renderer,std::move(map),camera,size,obsolete);
}
}
