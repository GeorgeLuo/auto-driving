#include "scene/map_loader.hpp"
#include "scene/material.hpp"
#include "scene/scenario.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace sim {
namespace {
// Of a checked document.
double value(const Json& object, const char* key) { return object.at(key).get<double>(); }

const Json* member(const Json& object, const char* key) {
    if (!object.is_object()) return nullptr;
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

void add_obstacles(Map& map, const Json& obstacles) {
    for (const auto& b : obstacles) {
        auto id = b.at("id").get<std::string>();
        bool boundary = b.at("boundary").get<bool>();
        double x = value(b,"x"), z = value(b,"z");
        double width = value(b,"width"), depth = value(b,"depth");
        double height = value(b,"height"), rotation = value(b,"rotationRadians");
        auto asset = std::make_shared<Asset>();
        VisualPart part;
        part.width = width;
        part.depth = depth;
        part.height = height;
        part.material = boundary ? "wall" : "obstacle";
        asset->visuals.push_back(std::move(part));
        // Boundary marks the wall finish. Its visible thickness is solid
        // independently of the geometric limit at the edge of the map.
        asset->collision = CollisionBox{width,depth};
        asset->collision_band = {0,height};
        map.objects.push_back({std::move(id),{{x,z},rotation},std::move(asset),{},{}});
    }
}

// Historical centered footprints extend upwards indefinitely. A floor
// object with that convention would be pinned by a ceiling. Bound its
// height once from the visual parts in their rolled and pitched poses.
double motion_top(const Asset& asset) {
    double declared = asset.collision_band.top;
    if (!asset.collision || std::isfinite(declared)) return declared;
    double top = 0;
    auto include = [&](const VisualPart& part) {
        double cp = std::cos(part.pitch);
        double x = cp*std::sin(part.roll), y = cp*std::cos(part.roll), z = -std::sin(part.pitch);
        if (part.mesh) {
            for (auto p : part.mesh->positions)
                top = std::max(top,part.offset.y+x*p.x+y*p.y+z*p.z);
        } else {
            double rise = std::abs(x)*part.width/2+std::max(0.,y)*part.height+std::abs(z)*part.depth/2;
            top = std::max(top,part.offset.y+rise);
        }
    };
    for (const auto& part : asset.visuals) include(part);
    for (const auto& part : asset.details) include(part);
    return top > asset.collision_band.bottom ? top : declared;
}

void add_instances(Map& map, const Json& instances, const AssetCatalog& assets) {
    for (const auto& instance : instances) {
        ObjectInstance object{
            instance.at("id").get<std::string>(),
            {{value(instance,"x"),value(instance,"z")},value(instance,"rotationRadians")},
            assets.objects.at(instance.at("asset").get<std::string>()),{},{},
        };
        if (instance.contains("material")) object.material = instance.at("material").get<std::string>();
        if (instance.contains("color")) object.color = rgb_color(instance.at("color"));
        if (instance.contains("motion")) {
            const auto& motion = instance.at("motion");
            object.motion = MotionProfile{value(motion,"massKg"),value(motion,"friction"),object.pose.position,motion_top(*object.asset)};
        }
        map.objects.push_back(std::move(object));
    }
}

// Names that contain the unknown one or are part of it, as a hint.
template<class Entries>
std::string similar(const std::string& name, const Entries& entries) {
    std::vector<std::string> found;
    for (const auto& entry : entries)
        if (!name.empty() && (entry.first.find(name) != std::string::npos || name.find(entry.first) != std::string::npos)) found.push_back(entry.first);
    std::sort(found.begin(),found.end());
    std::string text;
    for (std::size_t i=0;i<std::min<std::size_t>(4,found.size());++i) text += (i ? ", " : ". Similar: ")+found[i];
    return text;
}

void check_instances(const Json& instances, const AssetCatalog& assets, FieldProblems& problems) {
    std::size_t movable = 0;
    for (std::size_t i=0;i<instances.size();++i) {
        const auto& instance = instances[i];
        const auto at = "map.instances["+std::to_string(i)+"]";
        const auto text = [&](const char* key) {
            const auto* found = member(instance,key);
            return found && found->is_string() ? std::optional(found->get<std::string>()) : std::nullopt;
        };
        const auto add = [&](const char* key, const std::string& message) { problems.push_back({at+"."+key,message}); };
        const auto name = text("asset");
        const auto asset = name ? assets.objects.find(*name) : assets.objects.end();
        if (name && asset == assets.objects.end())
            add("asset","Unknown asset: "+*name+" in "+at+similar(*name,assets.objects));
        if (const auto material = text("material"); material && !assets.materials.count(*material))
            add("material","Unknown instance material: "+*material+" in "+at+similar(*material,assets.materials));
        if (!member(instance,"motion")) continue;
        if (++movable == std::size_t(scenario::most_movable)+1) add("motion","A map can have at most 32 objects with motion");
        if (asset == assets.objects.end()) continue;
        // Count generated slices too. A splayed three-leg stool uses 19.
        const auto& shape = *asset->second;
        const auto solids = shape.solids.size()+shape.collision.has_value();
        if (solids == 0 || solids > 32)
            add("motion",at+".motion needs an object with 1 to 32 collision solids. "+*name+" has "+std::to_string(solids));
    }
}

// A single light has a short form of its own.
void check_light(const Json& light, FieldProblems& problems) {
    const auto has = [&](const char* key) { return member(light,key) != nullptr; };
    if (!has("directionals") && !has("ambient") && !has("points") && !has("contactStrength")) return;
    for (const char* key : {"direction","shadowStrength","shadowSoftness"})
        if (has(key))
            problems.push_back({std::string("map.light.")+key,std::string("map.light.")+key+
                " describes a single light. Beside ambient, directionals, points or contactStrength it belongs into an entry of map.light.directionals"});
}

Vec3 read_point3(const Json& p) { return {value(p,"x"),value(p,"y"),value(p,"z")}; }

DirectionalLight read_directional(const Json& json) {
    DirectionalLight light;
    if (json.contains("direction")) light.direction = read_point3(json.at("direction"));
    if (json.contains("shadowStrength")) light.shadow_strength = value(json,"shadowStrength");
    if (json.contains("shadowSoftness")) light.shadow_softness = value(json,"shadowSoftness");
    if (json.contains("intensity")) light.intensity = value(json,"intensity");
    return light;
}

PointLight read_point(const Json& json) {
    PointLight light;
    light.position = read_point3(json.at("position"));
    if (json.contains("color")) light.color = rgb_color(json.at("color"));
    if (json.contains("intensity")) light.intensity = value(json,"intensity");
    if (json.contains("range")) light.range = value(json,"range");
    if (json.contains("shadowStrength")) light.shadow_strength = value(json,"shadowStrength");
    if (json.contains("shadowSoftness")) light.shadow_softness = value(json,"shadowSoftness");
    return light;
}

Lighting read_lighting(const Json& json) {
    const double lux = json.contains("lux") ? value(json,"lux") : Lighting{}.lux;
    if (!json.contains("directionals") && !json.contains("ambient") &&
        !json.contains("points") && !json.contains("contactStrength")) {
        Lighting lighting{{read_directional(json)},std::nullopt};
        lighting.lux = lux;
        return lighting;
    }
    Lighting lighting;
    lighting.lux = lux;
    lighting.ambient = json.contains("ambient") ? value(json,"ambient") : .4;
    if (json.contains("directionals")) {
        lighting.directionals.clear();
        for (const auto& light : json.at("directionals")) lighting.directionals.push_back(read_directional(light));
    }
    if (json.contains("contactStrength")) lighting.contact_strength = value(json,"contactStrength");
    if (json.contains("points"))
        for (const auto& light : json.at("points")) lighting.points.push_back(read_point(light));
    return lighting;
}
}

void check_map_rules(const Json& json, const AssetCatalog& assets, FieldProblems& problems) {
    const auto *obstacles = member(json,"obstacles"), *instances = member(json,"instances");
    if (json.is_object() && !obstacles && !instances)
        problems.push_back({"map.obstacles","Missing field: map.obstacles. Use [] for an empty room, or place objects with map.instances"});
    const auto count = [](const Json* list) { return list && list->is_array() ? list->size() : 0; };
    if (const auto total = count(obstacles)+count(instances); total > std::size_t(scenario::most_objects))
        problems.push_back({"map.instances","A map can have at most 1000 obstacles and instances together, not "+std::to_string(total)});
    if (count(instances)) check_instances(*instances,assets,problems);
    if (const auto* light = member(json,"light")) check_light(*light,problems);
    if (const auto* floor = member(json,"floorMaterial"); floor && floor->is_string())
        if (const auto name = floor->get<std::string>(); !assets.materials.count(name))
            problems.push_back({"map.floorMaterial","Unknown floor material: "+name+similar(name,assets.materials)});
}

Map read_map(const Json& json, const AssetCatalog& assets) {
    Map map{value(json,"columns"),value(json,"rows"),{},assets.materials,"floor",{}};
    if (json.contains("obstacles")) add_obstacles(map,json.at("obstacles"));
    if (json.contains("instances")) add_instances(map,json.at("instances"),assets);
    if (json.contains("light")) map.light = read_lighting(json.at("light"));
    if (json.contains("floorMaterial")) map.floor_material = json.at("floorMaterial").get<std::string>();
    return map;
}

Map load_map(const Json& json, const AssetCatalog& assets) {
    FieldProblems problems;
    check_fields(json,scenario::map,"map",problems);
    check_map_rules(json,assets,problems);
    raise(std::move(problems));
    return read_map(json,assets);
}

void apply_legacy_materials(Map& map, const Json& materials) {
    for (const auto* key : {"floor","obstacle","wall"})
        map.materials.at(key).base_color = rgb_color(materials.at(key));
    auto seed = materials.at("seed").get<uint32_t>();
    double scale = value(materials,"textureScale");
    for (const auto* key : {"floor","obstacle"}) {
        auto& texture = map.materials.at(key).texture;
        texture.seed = seed;
        texture.scale = scale;
    }
}

void set_floor_texture(Map& map, TextureKind kind) {
    const auto& floor = map.materials.at("floor");
    Material material{floor.base_color,{}};
    if (kind == TextureKind::floorboards) material.base_color = {186,131,84};
    if (kind == TextureKind::carpet) material.base_color = {128,143,153};
    material.texture.kind = kind;
    material.texture.seed = floor.texture.seed;
    material.texture.scale = floor.texture.scale*(kind == TextureKind::carpet ? .26 : 1.);
    // An instance can use the original floor material too. Override only the plane.
    map.floor_material = "fidelity-floor";
    while (map.materials.count(map.floor_material)) map.floor_material += '-';
    map.materials.emplace(map.floor_material,std::move(material));
}

void add_raised_floor(Map& map, Vec spawn, double heading) {
    double scale = std::min({1.,map.columns/5,map.rows/5});
    Vec center{spawn.x+.75*scale*std::cos(heading),spawn.z+.75*scale*std::sin(heading)};
    RaisedFloor floor{{center,-pi/2-heading},.40*scale,.20*scale,.06*scale};
    map.raised_floor = floor;

    // Inlaid safety stripe. All rings lie on the same four sloping planes.
    TriangleMesh rubber, stripe;
    auto ring = [&](TriangleMesh& mesh, double t) {
        double r = floor.half_extent-t*floor.bevel;
        for (Vec p : {Vec{-r,-r},{r,-r},{r,r},{-r,r}}) {
            mesh.positions.push_back({p.x,t*floor.height,p.z});
            mesh.uv.push_back({p.x,p.z});
        }
    };
    auto band = [&](TriangleMesh& mesh, double from, double to) {
        auto first = uint32_t(mesh.positions.size());
        ring(mesh,from);
        ring(mesh,to);
        for (uint32_t i=0;i<4;++i) {
            auto a = first+i, b = first+(i+1)%4;
            mesh.triangles.push_back({a,a+4,b+4});
            mesh.triangles.push_back({a,b+4,b});
        }
    };
    band(rubber,0,.18);
    band(stripe,.18,.40);
    band(rubber,.40,1);
    auto top = uint32_t(rubber.positions.size()-4);
    rubber.triangles.push_back({top,top+2,top+1});
    rubber.triangles.push_back({top,top+3,top+2});

    auto asset = std::make_shared<Asset>();
    auto surface = [&](TriangleMesh mesh, std::array<int,3> color) {
        VisualPart part;
        part.shape = Shape::mesh;
        part.mesh = std::make_shared<const TriangleMesh>(std::move(mesh));
        part.embedded_material = Material{color,{}};
        auto& texture = part.embedded_material->texture;
        texture.kind = TextureKind::grain;
        texture.seed = map.materials.at("floor").texture.seed;
        texture.scale = .45;
        asset->visuals.push_back(std::move(part));
    };
    surface(std::move(rubber),{64,72,77});
    surface(std::move(stripe),{241,180,48});
    // No collision box. The vehicle follows the surface, retaining its swept
    // collision tests against all pre-existing objects.
    map.objects.push_back({"raised-floor",floor.pose,std::move(asset),{},{}});
}
}
