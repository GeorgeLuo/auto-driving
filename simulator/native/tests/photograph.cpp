// Surfaces, light and construction details of photographic images.
#include "render/software/geometry.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include "server/world.hpp"
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <numeric>
#include <stdexcept>

namespace {
using namespace sim;
using namespace sim::software;
using Assets = std::shared_ptr<const AssetCatalog>;
constexpr ImageSize size{160,120};

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

template<class F>
void rejects(F&& work, const char* message) {
    try { work(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error(message);
}

// The gap between a point and a part, or zero inside it.
double gap(const VisualPart& part, Vec3 point) {
    const Transform frame(part.offset,part.rotation,part.pitch,part.roll);
    Vec3 p = frame.local_vector(point-frame.center);
    p.y -= part.height/2;
    const double a = part.width/2, b = part.height/2, c = part.depth/2;
    if (part.shape == Shape::cylinder)
        return std::hypot(std::max(0.,std::hypot(p.x/a,p.z/c)-1)*std::min(a,c),std::max(0.,std::abs(p.y)-b));
    if (part.shape == Shape::ellipsoid)
        return std::max(0.,std::sqrt(p.x*p.x/(a*a)+p.y*p.y/(b*b)+p.z*p.z/(c*c))-1)*std::min({a,b,c});
    return std::hypot(std::max(0.,std::abs(p.x)-a),std::max(0.,std::abs(p.y)-b),std::max(0.,std::abs(p.z)-c));
}

double gap(const CollisionBox& box, Vec3 p) {
    if (box.circular) return std::max(0.,std::hypot(p.x,p.z)-box.width/2);
    return std::hypot(std::max(0.,std::abs(p.x)-box.width/2),std::max(0.,std::abs(p.z)-box.depth/2));
}

void surface(const VisualPart& part, const std::function<void(Vec3)>& visit) {
    const Transform frame(part.offset,part.rotation,part.pitch,part.roll);
    const double a = part.width/2, b = part.height/2, c = part.depth/2;
    for (int i=-3;i<=3;++i) for (int j=-3;j<=3;++j) for (int k=-3;k<=3;++k) {
        if (std::max({std::abs(i),std::abs(j),std::abs(k)}) < 3) continue;
        Vec3 p{i/3.,j/3.,k/3.};
        if (part.shape == Shape::cylinder) {
            const double r = std::hypot(p.x,p.z), scale = r > 0 ? std::max(std::abs(p.x),std::abs(p.z))/r : 0;
            p = {p.x*scale,p.y,p.z*scale};
        } else if (part.shape == Shape::ellipsoid) p = unit(p);
        p = {a*p.x,b*p.y,c*p.z};
        if (part.edge_radius > 0) {
            // Pull the corners of a soft box onto its rounded surface.
            const double r = std::min({part.edge_radius,a,b,c});
            const Vec3 core{std::clamp(p.x,r-a,a-r),std::clamp(p.y,r-b,b-r),std::clamp(p.z,r-c,c-r)};
            p = core+unit(p-core)*r;
        }
        visit(frame.center+frame.world_vector({p.x,p.y+b,p.z}));
    }
}

// A car meets collision solids, so what it sees must agree with them. Within
// its reach a detail hugs a solid or a part of the default image, and a
// redrawn part leaves no empty obstacle behind.
void envelopes(const AssetCatalog& assets) {
    constexpr double reach = .26, flat = .02, fit = .0125, shrink = .06;
    int detailed = 0;
    for (const auto& [name,asset] : assets.objects) {
        if (asset->details.empty()) continue;
        ++detailed;
        for (const auto& detail : asset->details) surface(detail,[&](Vec3 p) {
            check(p.y > -.002,name+" has a detail below the floor");
            if (p.y > reach) return;
            double nearest = asset->collision ? gap(*asset->collision,p) : INFINITY;
            if (asset->collision && asset->collision->circular)
                check(nearest < 1e-9,name+" extends outside its round footprint");
            for (const auto& part : asset->visuals) nearest = std::min(nearest,gap(part,p));
            check(nearest < fit,name+" has a detail that strays by "+std::to_string(nearest));
        });
        for (size_t index : asset->replaced) surface(asset->visuals[index],[&](Vec3 p) {
            if (p.y < flat || p.y > reach || (asset->collision && gap(*asset->collision,p) > 0)) return;
            double nearest = INFINITY;
            for (const auto& detail : asset->details) nearest = std::min(nearest,gap(detail,p));
            for (size_t i=0;i<asset->visuals.size();++i)
                if (!std::binary_search(asset->replaced.begin(),asset->replaced.end(),i))
                    nearest = std::min(nearest,gap(asset->visuals[i],p));
            check(nearest < shrink,name+" hides a part without redrawing it");
        });
    }
    check(detailed >= 15,"Missing construction details");
}

// A floor that reaches past the far plane, so its edge is never in view.
Json course(Json config, Json instances, const char* floor) {
    config["map"] = {{"columns",60},{"rows",60},{"floorMaterial",floor},{"obstacles",Json::array()},{"instances",std::move(instances)},
        {"light",{{"ambient",.5},{"directionals",{{{"direction",{{"x",.5},{"y",1},{"z",-.3}}},{"intensity",.6},
                                                   {"shadowStrength",.9},{"shadowSoftness",.05}}}}}}};
    config["camera"]["fisheyeFovDegrees"] = 70;
    config["spawn"] = {{"x",-20},{"z",20},{"headingRadians",0}}; // out of the way, as tests place the camera
    return config;
}

// Linear light of a camera at the given place, before any sensor.
std::vector<double> see(const World& world, const Renderer& renderer, Vec3 position, double heading, bool photographic = true) {
    auto camera = world.camera_pose();
    camera.position = position;
    camera.direction = {std::cos(heading),std::sin(heading)};
    camera.projection.photographic = photographic;
    return renderer.render(world.configuration.map,camera,size).channels;
}

Json place(const char* asset, Vec at, double turn) {
    return {{"id","thing"},{"asset",asset},{"x",at.x},{"z",at.z},{"rotationRadians",turn}};
}

double share(const std::vector<double>& a, const std::vector<double>& b, double tolerance) {
    size_t same = 0;
    for (size_t i=0;i<a.size();++i) same += std::abs(a[i]-b[i]) <= tolerance;
    return double(same)/double(a.size());
}

// Patterns, details, occlusion and shadows all belong to their object. Move
// it together with the camera, and only the floor may change.
void travel(const Json& config, const Assets& assets, const Renderer& renderer) {
    const Vec start{.3,-.2}, shift{5.173,-3.391};
    auto view = [&](Json instances, const char* floor, Vec origin) {
        const World world(course(config,std::move(instances),floor),assets);
        return see(world,renderer,{origin.x-.8,.16,origin.z+.25},-.3);
    };
    const Vec end{start.x+shift.x,start.z+shift.z};
    for (const char* name : {"daypack","slumped-backpack","office-chair","printed-carton","studio-ball","three-leg-stool","slalom","studio-shoes"}) {
        // A luminous floor has no pattern, so the whole frame must match.
        const auto before = view({place(name,start,.7)},"glass-day",start), after = view({place(name,end,.7)},"glass-day",end);
        const auto empty = view(Json::array(),"glass-day",start);
        check(share(before,empty,.05) < .99,std::string(name)+" is missing from its view");
        check(share(before,after,1e-4) > .9999,std::string(name)+" changed when it moved");

        // On a matte floor the pattern cancels out of the ratio to an empty room.
        auto ratio = [&](Vec at) {
            auto with = view({place(name,at,.7)},"wall",at);
            const auto without = view(Json::array(),"wall",at);
            for (size_t i=0;i<with.size();++i) with[i] /= std::max(.001,without[i]);
            return with;
        };
        const auto shade = ratio(start), moved = ratio(end);
        check(std::count_if(shade.begin(),shade.end(),[](double v) { return v < .7; }) > 300,std::string(name)+" casts no shadow");
        check(share(shade,moved,.01) > .999,std::string(name)+" left its shadow behind");
    }
}

// Light is prepared once per immutable map. A renderer that has already drawn
// the room must not reuse it after an object has moved.
void moves(const Json& config, const Assets& assets, const Renderer& renderer) {
    auto world = [&](double x) { return World(course(config,{place("taped-carton",{x,0},.2)},"floor"),assets); };
    const auto here = world(.4), there = world(.55);
    const Vec3 eye{-.8,.16,.2};
    const auto first = see(here,renderer,eye,0), second = see(there,renderer,eye,0);
    check(first != second,"The moved carton stayed");
    check(second == see(there,*make_renderer("software",1),eye,0),"Stale light after a move");
    check(first == see(here,renderer,eye,0),"Moving back changed the image");
}

// Large surfaces that pass behind a point hide nothing of what it faces.
// Brightness must flow around a round object beside a long wall.
void surroundings(const Json& config, const Assets& assets, const Renderer& renderer) {
    auto json = course(config,{place("slalom",{.8,0},0),{{"id","wall"},{"asset","pit-wall"},{"x",0},{"z",-1.3},{"rotationRadians",0}},
                               {{"id","side"},{"asset","pit-wall"},{"x",2.6},{"z",0},{"rotationRadians",-pi/2}}},"floor");
    json["map"]["light"]["directionals"][0]["intensity"] = 0;
    const World world(json,assets);
    for (double angle : {.2,.9,1.6,2.3,3.0,3.7}) {
        const Vec3 eye{.8-.75*std::cos(angle),.16,-.75*std::sin(angle)};
        const auto light = see(world,renderer,eye,angle);
        double least = 1e9, most = 0, step = 0, last = -1;
        for (int x=size.width/2-16;x<size.width/2+16;++x) {
            double sum = 0;
            for (int y=46;y<54;++y) sum += light[3*(size_t(y)*size.width+x)]/8;
            least = std::min(least,sum);
            most = std::max(most,sum);
            if (last >= 0) step = std::max(step,std::abs(sum-last));
            last = sum;
        }
        check(step < .12*most && least > .45*most,"A wall behind a drum darkened it at "+std::to_string(angle));
    }
}

void repeatable(const Json& config, const Assets& assets, const std::filesystem::path& maps) {
    const auto one = make_renderer("software",1), four = make_renderer("software",4);
    for (const char* map : {"room-run6","studio","switchyard"}) {
        const World world(read_json(maps/(std::string(map)+".json")),assets);
        const auto camera = world.camera_pose();
        const double heading = std::atan2(camera.direction.z,camera.direction.x);
        const auto image = see(world,*one,camera.position,heading);
        check(image == see(world,*four,camera.position,heading),std::string("Worker count changed ")+map);
        check(std::all_of(image.begin(),image.end(),[](double v) { return std::isfinite(v) && v >= 0; }),"Light out of range");
    }
    // Details are for photographic images alone.
    auto plain = std::make_shared<AssetCatalog>(*assets);
    for (auto& [name,asset] : plain->objects) {
        auto copy = *asset;
        copy.details.clear();
        copy.replaced.clear();
        asset = std::make_shared<const Asset>(std::move(copy));
    }
    const auto json = course(config,{place("daypack",{.5,0},.4),{{"id","chair"},{"asset","office-chair"},{"x",1},{"z",-.6},{"rotationRadians",0}}},"floor");
    const World detailed(json,assets), bare(json,plain);
    const Vec3 eye{-.3,.16,.1};
    check(see(detailed,*one,eye,-.2,false) == see(bare,*one,eye,-.2,false),"Details reached the standard image");
    check(see(detailed,*one,eye,-.2) != see(bare,*one,eye,-.2),"Details missing from the photographic image");
}

void loading(const std::filesystem::path& directory) {
    namespace fs = std::filesystem;
    const auto work = fs::temp_directory_path()/new_epoch();
    fs::create_directories(work);
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code error; fs::remove_all(path,error); } } cleanup{work};
    const JsonAssetLoader loader;
    auto load = [&](const Json& json) {
        std::ofstream(work/"thing.json") << json;
        return loader.load(work/"thing.json");
    };
    const auto pack = read_json(directory/"objects"/"daypack.json");
    const auto asset = load(pack);
    check(asset.details.size() == pack.at("details").size() && asset.replaced.size() == pack.at("replaces").size(),"Details not loaded");
    auto changed = [&](const char* key, Json value) {
        auto json = pack;
        json[key] = std::move(value);
        return json;
    };
    rejects([&] { load(changed("details","none")); },"Details of the wrong type accepted");
    rejects([&] { load(changed("details",Json::array())); },"Replaced parts without details accepted");
    rejects([&] { load(changed("replaces",{0,99})); },"Replaced part out of range accepted");
    rejects([&] { load(changed("replaces",{1,0})); },"Unordered replaced parts accepted");

    fs::create_directories(work/"objects");
    fs::create_directories(work/"textures");
    fs::copy(directory/"textures",work/"textures",fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    auto materials = read_json(directory/"materials.json");
    auto catalog = [&](const Json& json) {
        std::ofstream(work/"materials.json") << json;
        return load_asset_catalog(work);
    };
    check(catalog(materials).materials.at("floor").finish == Finish::concrete,"Finish not loaded");
    for (const Json& change : {Json{{"finish","velvet"}},Json{{"gloss",1.5}}}) {
        auto json = materials;
        json["floor"].update(change);
        rejects([&] { catalog(json); },"Invalid finish or gloss accepted");
    }
    auto stray = pack;
    stray["details"][0]["material"] = "unobtainium";
    std::ofstream(work/"objects"/"thing.json") << stray;
    rejects([&] { catalog(materials); },"Detail of an unknown material accepted");
}
}

int main(int, char** argv) {
    try {
        const std::filesystem::path map = argv[1], directory = argv[2];
        const auto config = read_json(map);
        const Assets assets = std::make_shared<const AssetCatalog>(load_asset_catalog(directory));
        const auto renderer = make_renderer("software",1);
        envelopes(*assets);
        travel(config,assets,*renderer);
        moves(config,assets,*renderer);
        surroundings(config,assets,*renderer);
        repeatable(config,assets,map.parent_path());
        loading(directory);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
